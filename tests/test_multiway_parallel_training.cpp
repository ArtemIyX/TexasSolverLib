#include "solver/multiway/abstraction/multiway_action_abstraction.hpp"
#include "solver/multiway/abstraction/multiway_bucket_model.hpp"
#include "solver/multiway/abstraction/multiway_public_builder.hpp"
#include "solver/multiway/blueprint/multiway_blueprint_trainer.hpp"
#include "solver/multiway/engine/multiway_external_storage.hpp"
#include "solver/multiway/engine/multiway_traversal.hpp"
#include "solver/multiway/engine/multiway_memory.hpp"
#include "solver/multiway/engine/multiway_worker_topology.hpp"
#include "solver/multiway/workflow/multiway_workflow_config.hpp"
#include "test_harness.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

	constexpr std::uint8_t card(std::uint8_t rank, std::uint8_t suit)
	{
		return texas::card_to_int(rank, suit);
	}

	const std::vector<std::uint8_t> kBoard = {
		card(2, 0),
		card(7, 1),
		card(9, 2),
		card(4, 3),
		card(6, 0),
	};

	class TestDirectory
	{
	public:
		TestDirectory()
		{
			static std::atomic<std::uint32_t> next{ 0U };
			const auto root = std::filesystem::temp_directory_path();
			for (;;)
			{
				const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
				path_ = root / ("texassolver_negative_row_cache_" + std::to_string(unique)
					+ "_" + std::to_string(next.fetch_add(1U)));
				std::error_code error;
				if (std::filesystem::create_directory(path_, error))
					break;
				if (error)
					throw std::runtime_error("test directory cannot be created");
			}
		}
		~TestDirectory()
		{
			std::error_code ignored;
			std::filesystem::remove_all(path_, ignored);
		}
		[[nodiscard]] std::filesystem::path child(const char* name) const { return path_ / name; }

	private:
		std::filesystem::path path_;
	};

	texas::solver::multiway::MultiwayWorkflowConfig workflow_config(
		const std::filesystem::path& storage_directory, bool negative_cache_enabled)
	{
		using namespace texas::solver::multiway;
		const auto text = std::string(
			"schema_version=1\nprofile_kind=acceptance\nprofile_id=F1-DEV-12-v1\nplayers=6\n"
			"initial_stack_chips=10000\nsmall_blind_chips=50\nbig_blind_chips=100\nante_chips=0\n"
			"rake=0\npreflop_classes=169\nflop_buckets=12\nturn_buckets=12\nriver_buckets=12\n"
			"storage_backend=ExternalCompactInt32\npublic_catalog_cache_bytes=65536\nrow_page_cache_bytes=4194304\n"
			"maximum_wal_bytes=1048576\nsegment_target_bytes=1048576\ncompaction_fan_in=4\n"
			"compaction_scratch_bytes=65536\ndisk_reserve_bytes=1048576\nsynchronous_durability=false\n"
			"max_decision_depth=64\nmax_public_chance_depth=3\ndeterministic_seed=1\nreference_worker_count=1\n"
			"target_trajectories=50000000\n")
			+ "storage_directory=" + storage_directory.generic_string() + "\nnegative_row_cache_enabled="
			+ (negative_cache_enabled ? "true\n" : "false\n");
		return parse_multiway_workflow_config(text);
	}

	std::vector<std::uint32_t> one_bucket_assignments()
	{
		std::vector<std::uint32_t> result(texas::MULTIWAY_HOLE_COMBINATION_COUNT, 0U);
		for (std::uint8_t first = 0U; first < 52U; ++first)
		{
			for (std::uint8_t second = static_cast<std::uint8_t>(first + 1U); second < 52U; ++second)
			{
				for (const auto board_card : kBoard)
				{
					if (first == board_card || second == board_card)
					{
						result[texas::MultiwayBucketTable::hole_index({ first, second })] =
							texas::MULTIWAY_INVALID_BUCKET;
					}
				}
			}
		}
		return result;
	}

	texas::MultiwayRootSnapshot make_root(const texas::MultiwayActionAbstraction& abstraction)
	{
		texas::MultiwayGameConfig game;
		game.starting_stacks = { 1000, 1000, 1000 };
		game.initial_contributions = { 0, 0, 0 };
		game.initial_street_contributions = { 0, 0, 0 };
		game.first_player = 0;
		game.big_blind = 100;
		game.street = texas::Street::River;
		const auto betting = texas::MultiwayState::initial(game).snapshot();
		texas::MultiwayRootSnapshot root;
		root.public_state = texas::MultiwayPublicBuilder::make_root(
			betting, kBoard, abstraction.make_legal_actions(betting));
		root.root_infoset = { root.public_state.id, 0 };
		root.root_bucket = 0U;
		root.seat_order = { 0, 1, 2 };
		root.next_street_first_seat = 0;
		root.odd_chip_first_seat = 0;
		root.private_ranges.board = kBoard;
		root.private_ranges.ranges = {
			{ { { card(14, 0), card(13, 0) }, 1.0 } },
			{ { { card(12, 0), card(11, 0) }, 1.0 } },
			{ { { card(10, 0), card(8, 0) }, 1.0 } },
		};
		root.action_abstraction_version = 1U;
		root.leaf_model_version = 1U;
		return root;
	}

	texas::Value deterministic_leaf(
		const texas::MultiwayLeafEvaluationRequest& request, const void*) noexcept
	{
		const auto traverser = static_cast<std::size_t>(request.traverser);
		return static_cast<texas::Value>(
			request.betting->contributions[traverser] - request.betting->current_bet);
	}

#pragma pack(push, 8)
	struct SkewedLeafGate
	{
		mutable std::atomic<bool> delayed_worker_entered{ false };
		mutable std::atomic<bool> other_worker_reached_leaf{ false };
		mutable std::atomic<bool> release_delayed_worker{ false };
	};
#pragma pack(pop)

#pragma pack(push, 8)
	struct WorkerRunReleaseGuard
	{
		std::atomic<bool>& release_gate;
		std::thread& worker_thread;

		~WorkerRunReleaseGuard()
		{
			release_gate.store(true, std::memory_order_release);
			if (worker_thread.joinable())
				worker_thread.join();
		}
	};
#pragma pack(pop)

	texas::Value skewed_completion_leaf(
		const texas::MultiwayLeafEvaluationRequest& request, const void* context) noexcept
	{
		const auto& gate = *static_cast<const SkewedLeafGate*>(context);
		if (request.traverser == 0)
		{
			gate.delayed_worker_entered.store(true, std::memory_order_release);
			while (!gate.release_delayed_worker.load(std::memory_order_acquire))
				std::this_thread::yield();
		}
		else
			gate.other_worker_reached_leaf.store(true, std::memory_order_release);
		return deterministic_leaf(request, nullptr);
	}

	texas::MultiwayModelIdentity training_identity(std::uint32_t workers)
	{
		texas::MultiwayBlueprintTrainingConfig config;
		config.limits.worker_count = workers;
		config.limits.trajectories_per_batch = 32U;
		config.limits.max_public_states = 256U;
		config.limits.max_sparse_rows = 128U;
		config.limits.max_sparse_values = 1024U;
		config.limits.max_worker_delta_entries = 2048U;
		config.limits.max_discovery_entries = 8192U;
		config.limits.max_batches = 1024U;
		return config.identity();
	}

#pragma pack(push, 8)
	struct ParallelTrainingFixture
	{
		explicit ParallelTrainingFixture(
			std::uint32_t workers,
			std::size_t max_public_states = 256U,
			std::size_t delta_capacity = 2048U,
			bool immutable_epochs = false,
			texas::MultiwaySchedulerMode scheduler_mode = texas::MultiwaySchedulerMode::Fixed,
			std::uint32_t dynamic_chunk_size = texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
			bool pin_workers = false,
			texas::MultiwaySearchProfileMode profile_mode = texas::MultiwaySearchProfileMode::Disabled,
			std::size_t explicit_regret_capacity = 0U,
			std::size_t explicit_continuation_capacity = 0U,
			std::size_t explicit_discovery_public_state_capacity = 0U,
			std::size_t explicit_discovery_row_capacity = 0U,
			texas::solver::multiway::MultiwayWorkflowConfig external_workflow = {})
			: root(make_root(abstraction)), request(root, [] {
              texas::MultiwayCFRConfig cfr;
              cfr.player_count = 3U;
			return cfr; }(), [workers, max_public_states, delta_capacity, explicit_regret_capacity, explicit_continuation_capacity, explicit_discovery_public_state_capacity, explicit_discovery_row_capacity, external_workflow] {
              texas::MultiwaySolverLimits limits;
              limits.worker_count = workers;
              limits.trajectories_per_batch = 32U;
              limits.max_public_states = max_public_states;
              limits.max_sparse_rows = 128U;
              limits.max_sparse_values = 1024U;
              limits.max_worker_delta_entries = delta_capacity;
              limits.max_discovery_entries = delta_capacity * 4U;
              if (explicit_regret_capacity != 0U)
                  limits.max_regret_delta_entries_per_worker = explicit_regret_capacity;
              if (explicit_continuation_capacity != 0U)
                  limits.max_continuation_delta_entries_per_worker = explicit_continuation_capacity;
              if (explicit_discovery_public_state_capacity != 0U)
                  limits.max_discovery_public_states_per_worker = explicit_discovery_public_state_capacity;
              if (explicit_discovery_row_capacity != 0U)
                  limits.max_discovery_rows_per_worker = explicit_discovery_row_capacity;
              limits.max_batches = 1024U;
			  limits.storage_backend = external_workflow.storage_backend != "ExternalCompactInt32"
				  ? texas::MultiwaySolverLimits::StorageBackend::CompactInt32
				  : texas::MultiwaySolverLimits::StorageBackend::ExternalCompactInt32;
			  if (limits.storage_backend == texas::MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
			  {
				  texas::solver::multiway::apply_multiway_workflow_external_storage_config(
					  external_workflow, limits);
			  }
              return limits; }()), coordinator(request), buckets({ texas::MultiwayBucketTable([] {
                  texas::MultiwayBlueprintConfig config;
              config.player_count = 3U;
				   return texas::make_multiway_model_identity(config); }(), texas::Street::River, kBoard, 1U, one_bucket_assignments()) }), evaluator{ deterministic_leaf, nullptr }, traversal(coordinator, request.root(), abstraction, buckets, &evaluator, 1U), runner(traversal, coordinator, workers, texas::MultiwayWorkerStreamCapacities{ explicit_regret_capacity == 0U ? delta_capacity : explicit_regret_capacity, explicit_continuation_capacity == 0U ? delta_capacity : explicit_continuation_capacity, explicit_discovery_public_state_capacity, explicit_discovery_row_capacity }, profile_mode, pin_workers, immutable_epochs, scheduler_mode, dynamic_chunk_size), trainer(training_identity(workers), runner, coordinator, {}, 0x77U, workers, 123456U) {}

		texas::MultiwayActionAbstraction abstraction;
		texas::MultiwayRootSnapshot root;
		texas::MultiwaySolveRequest request;
		texas::MultiwaySolverCoordinator coordinator;
		texas::MultiwayBucketRegistry buckets;
		texas::MultiwayLeafEvaluator evaluator;
		texas::MultiwayRootExternalSamplingTraversal traversal;
		texas::MultiwayRootBatchRunner runner;
		texas::MultiwayBlueprintTrainer trainer;
	};
#pragma pack(pop)

	void expect_same_storage(
		const texas::MultiwayCoordinatorCheckpoint& expected,
		const texas::MultiwayCoordinatorCheckpoint& actual)
	{
		EXPECT_EQ(actual.public_states.size(), expected.public_states.size());
		for (std::size_t index = 0U; index < expected.public_states.size(); ++index)
		{
			EXPECT_EQ(actual.public_states[index].id, expected.public_states[index].id);
		}
		EXPECT_EQ(actual.storage.shapes.size(), expected.storage.shapes.size());
		for (std::size_t index = 0U; index < expected.storage.shapes.size(); ++index)
		{
			EXPECT_EQ(actual.storage.shapes[index].infoset, expected.storage.shapes[index].infoset);
			EXPECT_EQ(actual.storage.shapes[index].bucket_count, expected.storage.shapes[index].bucket_count);
			EXPECT_EQ(actual.storage.shapes[index].action_count, expected.storage.shapes[index].action_count);
		}
		EXPECT_EQ(actual.storage.regrets, expected.storage.regrets);
		EXPECT_EQ(actual.storage.strategy_sums, expected.storage.strategy_sums);
		EXPECT_EQ(actual.terminal_visits, expected.terminal_visits);
		EXPECT_EQ(actual.leaf_visits, expected.leaf_visits);
		EXPECT_EQ(actual.last_merged_stream_fingerprint, expected.last_merged_stream_fingerprint);
	}

	void expect_same_policy_rows(
		const texas::MultiwayFullBlueprintArtifact& expected,
		const texas::MultiwayFullBlueprintArtifact& actual)
	{
		EXPECT_EQ(actual.rows.size(), expected.rows.size());
		for (std::size_t row = 0U; row < expected.rows.size(); ++row)
		{
			EXPECT_EQ(actual.rows[row].infoset, expected.rows[row].infoset);
			EXPECT_EQ(actual.rows[row].bucket, expected.rows[row].bucket);
			EXPECT_EQ(actual.rows[row].action_menu_id, expected.rows[row].action_menu_id);
			EXPECT_EQ(actual.rows[row].actions.size(), expected.rows[row].actions.size());
			for (std::size_t action = 0U; action < expected.rows[row].actions.size(); ++action)
			{
				EXPECT_EQ(actual.rows[row].actions[action].action, expected.rows[row].actions[action].action);
				EXPECT_EQ(actual.rows[row].actions[action].probability,
					expected.rows[row].actions[action].probability);
			}
		}
	}

#pragma pack(push, 8)
	struct ExternalRootBucketSnapshot
	{
		std::uint8_t action_count = 0U;
		std::array<std::int32_t, texas::MULTIWAY_MAX_ABSTRACTED_ACTIONS> regrets{};
		std::array<std::uint64_t, texas::MULTIWAY_MAX_ABSTRACTED_ACTIONS> strategy_masses{};
	};
#pragma pack(pop)

	ExternalRootBucketSnapshot read_external_root_bucket(
		ParallelTrainingFixture& fixture)
	{
		using namespace texas::solver::multiway;
		ExternalRootBucketSnapshot result{};
		MultiwayExternalRowBinding binding{};
		{
			auto lease = fixture.coordinator.acquire_checkpoint_lease();
			const auto* external = lease.external_storage();
			EXPECT_TRUE(external != nullptr);
			if (external == nullptr || !external->compact_storage().lookup_row(
				fixture.request.root().root_infoset, binding))
			{
				EXPECT_TRUE(false);
				return result;
			}
		}
		result.action_count = binding.action_count();
		auto epoch = fixture.traversal.begin_external_read_epoch();
		auto bucket = fixture.coordinator.pin_external_read_bucket_epoch(
			binding, fixture.request.root().root_bucket, epoch,
			result.regrets.data(), result.strategy_masses.data());
		for (std::size_t action = 0U; action < result.action_count; ++action)
		{
			const auto cell = action * bucket.page.action_stride + bucket.local_bucket;
			result.regrets[action] = bucket.page.regrets[cell];
			result.strategy_masses[action] = bucket.page.strategy_masses[cell];
		}
		fixture.coordinator.unpin_external_read_bucket_epoch(bucket);
		epoch.reset();
		return result;
	}

#pragma pack(push, 8)
	struct BatchProgressCapture
	{
		std::vector<std::uint64_t> batches;
		std::vector<std::uint64_t> trajectories;
	};
#pragma pack(pop)

	void capture_batch_progress(
		const texas::MultiwayBlueprintTrainingStatus& status,
		void* context)
	{
		auto& capture = *static_cast<BatchProgressCapture*>(context);
		capture.batches.push_back(status.batches);
		capture.trajectories.push_back(status.trajectories);
	}

	bool corrupt_external_page_record(
		const std::filesystem::path& storage_directory,
		std::uint64_t page_generation,
		std::uint64_t page_id)
	{
		const auto pages_directory = storage_directory / "pages";
		const auto stem = "run_" + std::to_string(page_generation);
		const auto index_path = pages_directory / (stem + ".idx");
		const auto data_path = pages_directory / (stem + ".dat");
		std::error_code error;
		const auto index_bytes = std::filesystem::file_size(index_path, error);
		if (error)
			return false;
		const auto data_bytes = std::filesystem::file_size(data_path, error);
		if (error)
			return false;
		if (index_bytes == 0U || index_bytes % sizeof(std::uint64_t) != 0U)
			return false;
		const auto record_count = index_bytes / sizeof(std::uint64_t);
		if (record_count == 0U || data_bytes % record_count != 0U)
			return false;
		const auto record_bytes = data_bytes / record_count;
		std::ifstream index(index_path, std::ios::binary);
		std::fstream data(data_path, std::ios::binary | std::ios::in | std::ios::out);
		if (!index || !data)
			return false;
		for (std::uint64_t record = 0U; record < record_count; ++record)
		{
			std::array<std::uint8_t, sizeof(std::uint64_t)> key_bytes{};
			index.read(reinterpret_cast<char*>(key_bytes.data()),
				static_cast<std::streamsize>(key_bytes.size()));
			if (!index)
				return false;
			std::uint64_t key = 0U;
			for (std::size_t byte = 0U; byte < key_bytes.size(); ++byte)
				key |= static_cast<std::uint64_t>(key_bytes[byte]) << (byte * 8U);
			if (key != page_id)
				continue;
			const auto payload_identity_offset = record * record_bytes + 16U;
			data.seekg(static_cast<std::streamoff>(payload_identity_offset));
			char value = 0;
			data.read(&value, 1);
			if (!data)
				return false;
			value ^= 0x01;
			data.seekp(static_cast<std::streamoff>(payload_identity_offset));
			data.write(&value, 1);
			return static_cast<bool>(data);
		}
		return false;
	}

} // namespace

TEST_CASE(multiway_training_batch_progress_reports_each_completed_batch)
{
	ParallelTrainingFixture first(4U);
	ParallelTrainingFixture second(4U);
	BatchProgressCapture first_progress;
	BatchProgressCapture second_progress;
	first.trainer.run_batches(3U, 32U, 0x77U, capture_batch_progress, &first_progress);
	second.trainer.run_batches(3U, 32U, 0x77U, capture_batch_progress, &second_progress);

	EXPECT_EQ(first_progress.batches.size(), 3U);
	EXPECT_EQ(first_progress.batches[0U], 1U);
	EXPECT_EQ(first_progress.batches[1U], 2U);
	EXPECT_EQ(first_progress.batches[2U], 3U);
	EXPECT_EQ(first_progress.trajectories[0U], 32U);
	EXPECT_EQ(first_progress.trajectories[1U], 64U);
	EXPECT_EQ(first_progress.trajectories[2U], 96U);
	EXPECT_EQ(first_progress.batches, second_progress.batches);
	EXPECT_EQ(first_progress.trajectories, second_progress.trajectories);
	EXPECT_EQ(first.trainer.status().merged_stream_fingerprint,
		second.trainer.status().merged_stream_fingerprint);
}

TEST_CASE(multiway_external_negative_row_cache_modes_preserve_solver_output)
{
	TestDirectory directories;
	const auto enabled_config = workflow_config(directories.child("enabled"), true);
	const auto disabled_config = workflow_config(directories.child("disabled"), false);
	ParallelTrainingFixture enabled(1U, 256U, 2048U, false,
		texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
		false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U, enabled_config);
	ParallelTrainingFixture disabled(1U, 256U, 2048U, false,
		texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
		false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U, disabled_config);
	enabled.trainer.run_batches(3U, 32U, 0x77U);
	disabled.trainer.run_batches(3U, 32U, 0x77U);

	const auto enabled_policy = enabled.trainer.export_full_policy();
	const auto disabled_policy = disabled.trainer.export_full_policy();
	expect_same_policy_rows(enabled_policy, disabled_policy);
	EXPECT_EQ(enabled.trainer.status().batches, disabled.trainer.status().batches);
	EXPECT_EQ(enabled.trainer.status().trajectories, disabled.trainer.status().trajectories);
	const texas::MultiwayInfosetId absent{ { 999999U }, 0 };
	const auto enabled_hits = enabled.trainer.external_storage_telemetry(false).rows.negative_cache_hits;
	EXPECT_TRUE(!enabled.coordinator.has_infoset_row(absent));
	EXPECT_TRUE(!enabled.coordinator.has_infoset_row(absent));
	EXPECT_TRUE(enabled.trainer.external_storage_telemetry(false).rows.negative_cache_hits > enabled_hits);
	EXPECT_TRUE(!disabled.coordinator.has_infoset_row(absent));
	EXPECT_TRUE(!disabled.coordinator.has_infoset_row(absent));
	const auto disabled_rows = disabled.trainer.external_storage_telemetry(false).rows;
	EXPECT_EQ(disabled_rows.negative_cache_hits, 0U);
}

TEST_CASE(multiway_external_read_epoch_releases_after_runner_cancellation)
{
	TestDirectory directories;
	const auto external_config = workflow_config(directories.child("cancelled"), false);
	ParallelTrainingFixture fixture(1U, 256U, 2048U, true,
		texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
		false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U,
		external_config);
	fixture.trainer.run_batches(1U, 32U, 0x77U);
	const auto deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
	const auto result = fixture.runner.run(0U, 1U, 0x77U, 1.0, deadline);
	EXPECT_EQ(result.trajectories_attempted, 0U);
	EXPECT_TRUE(!result.clean);
	const auto generation_before_mutation =
		fixture.trainer.external_storage_telemetry(false).training_generation;
	static_cast<void>(fixture.coordinator.prune_negative_regrets());
	EXPECT_TRUE(fixture.trainer.external_storage_telemetry(false).training_generation >
		generation_before_mutation);
}

TEST_CASE(multiway_external_read_epoch_reopens_pages_from_restored_checkpoint)
{
	using namespace texas::solver::multiway;
	TestDirectory directories;
	const auto storage_directory = directories.child("checkpoint_restore");
	const auto external_config = workflow_config(storage_directory, false);
	const auto checkpoint_path = directories.child("training.checkpoint");
	MultiwayExternalCheckpointManifest checkpoint{};
	ExternalRootBucketSnapshot expected{};
	{
		ParallelTrainingFixture fixture(1U, 256U, 2048U, true,
			texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
			false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U,
			external_config);
		fixture.trainer.run_batches(1U, 32U, 0x77U);
		expected = read_external_root_bucket(fixture);
		EXPECT_TRUE(expected.action_count > 0U);
		checkpoint = fixture.trainer.save_external_checkpoint_atomic(
			checkpoint_path, 0x77U, 0x88U);
		fixture.trainer.run_batches(1U, 32U, 0x77U);
	}
	const auto restored = restore_multiway_external_checkpoint(
		checkpoint_path, storage_directory, checkpoint.model_identity_hash,
		checkpoint.workflow_identity_hash, checkpoint.storage_identity_hash,
		checkpoint.schedule_hash, false);
	EXPECT_EQ(restored.generation.generation, checkpoint.generation.generation);
	ParallelTrainingFixture reopened(1U, 256U, 2048U, true,
		texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
		false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U,
		external_config);
	const auto actual = read_external_root_bucket(reopened);
	EXPECT_EQ(actual.action_count, expected.action_count);
	for (std::size_t action = 0U; action < expected.action_count; ++action)
	{
		EXPECT_EQ(actual.regrets[action], expected.regrets[action]);
		EXPECT_EQ(actual.strategy_masses[action], expected.strategy_masses[action]);
	}
}

TEST_CASE(multiway_external_read_epoch_releases_after_worker_page_error)
{
	using namespace texas::solver::multiway;
	TestDirectory directories;
	const auto storage_directory = directories.child("worker_error");
	const auto external_config = workflow_config(storage_directory, false);
	{
		ParallelTrainingFixture seed(1U, 256U, 2048U, true,
			texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
			false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U,
			external_config);
		seed.trainer.run_batches(1U, 32U, 0x77U);
	}

	ParallelTrainingFixture fixture(1U, 256U, 2048U, true,
		texas::MultiwaySchedulerMode::Fixed, texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE,
		false, texas::MultiwaySearchProfileMode::Disabled, 0U, 0U, 0U, 0U,
		external_config);
	std::uint64_t page_generation = 0U;
	std::uint64_t page_id = 0U;
	{
		auto lease = fixture.coordinator.acquire_checkpoint_lease();
		const auto* external = lease.external_storage();
		EXPECT_TRUE(external != nullptr);
		if (external == nullptr)
			return;
		MultiwayExternalRowBinding binding{};
		const auto& compact = external->compact_storage();
		if (!compact.lookup_row(fixture.request.root().root_infoset, binding))
		{
			EXPECT_TRUE(false);
			return;
		}
		page_generation = compact.page_generation();
		page_id = binding.first_page_id()
			+ fixture.request.root().root_bucket / fixture.request.limits().compact_page_width;
	}
	EXPECT_TRUE(corrupt_external_page_record(storage_directory, page_generation, page_id));
	EXPECT_THROW(fixture.runner.run(0U, 1U, 0x77U), std::invalid_argument);
	// Corruption makes the next mutation fail during page decode. A leaked worker
	// lease would reject it earlier with a logic_error while closing admission.
	EXPECT_THROW(fixture.coordinator.prune_negative_regrets(), std::invalid_argument);
}

TEST_CASE(multiway_memory_worker_attribution_scales_from_one_to_four_workers)
{
	ParallelTrainingFixture one(1U, 64U, 32U);
	ParallelTrainingFixture four(4U, 64U, 32U);
	const auto one_snapshot = texas::solver::multiway::capture_multiway_memory_subsystems(nullptr, nullptr, &one.runner);
	const auto four_snapshot = texas::solver::multiway::capture_multiway_memory_subsystems(nullptr, nullptr, &four.runner);
	EXPECT_EQ(one_snapshot.worker_count, 1U);
	EXPECT_EQ(four_snapshot.worker_count, 4U);
	EXPECT_EQ(four_snapshot.worker_regret_delta_stream.retained_capacity_bytes,
		4U * one_snapshot.worker_regret_delta_stream.retained_capacity_bytes);
	EXPECT_EQ(four_snapshot.worker_continuation_delta_stream.retained_capacity_bytes,
		4U * one_snapshot.worker_continuation_delta_stream.retained_capacity_bytes);
	EXPECT_EQ(four_snapshot.discovery_public_state_stream.retained_capacity_bytes,
		4U * one_snapshot.discovery_public_state_stream.retained_capacity_bytes);
	EXPECT_EQ(four_snapshot.discovery_row_stream.retained_capacity_bytes,
		4U * one_snapshot.discovery_row_stream.retained_capacity_bytes);
	EXPECT_EQ(four_snapshot.worker_action_menu_scratch.retained_capacity_bytes,
		4U * one_snapshot.worker_action_menu_scratch.retained_capacity_bytes);
	EXPECT_EQ(four_snapshot.worker_traversal_scratch.retained_capacity_bytes,
		4U * one_snapshot.worker_traversal_scratch.retained_capacity_bytes);
	std::uint64_t per_worker_total = 0U;
	for (std::size_t worker = 0U; worker < four_snapshot.worker_count; ++worker)
		per_worker_total += four_snapshot.workers[worker].total.retained_capacity_bytes;
	EXPECT_EQ(per_worker_total,
		four_snapshot.worker_regret_delta_stream.retained_capacity_bytes + four_snapshot.worker_continuation_delta_stream.retained_capacity_bytes + four_snapshot.discovery_public_state_stream.retained_capacity_bytes + four_snapshot.discovery_row_stream.retained_capacity_bytes + four_snapshot.worker_action_menu_scratch.retained_capacity_bytes + four_snapshot.worker_traversal_scratch.retained_capacity_bytes);
}

TEST_CASE(multiway_memory_worker_streams_use_distinct_explicit_capacities)
{
	ParallelTrainingFixture fixture(
		2U, 256U, 2048U, true, texas::MultiwaySchedulerMode::Fixed,
		texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE, false,
		texas::MultiwaySearchProfileMode::Disabled, 7U, 3U, 11U, 5U);
	const auto snapshot = fixture.runner.memory_snapshot();
	EXPECT_EQ(snapshot.worker_count, 2U);
	EXPECT_EQ(snapshot.workers[0U].regret_delta_stream.retained_capacity_bytes,
		7U * sizeof(texas::MultiwayWorkerDelta));
	EXPECT_EQ(snapshot.workers[0U].continuation_delta_stream.retained_capacity_bytes,
		3U * sizeof(texas::MultiwayContinuationDelta));
	EXPECT_EQ(snapshot.workers[0U].discovery_public_states.retained_capacity_bytes,
		11U * sizeof(texas::MultiwayPublicStateDescriptor));
	EXPECT_EQ(snapshot.workers[0U].discovery_rows.retained_capacity_bytes,
		5U * sizeof(texas::MultiwaySparseRowShape));

	const auto result = fixture.runner.run(0U, 1U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_TRUE(!result.affinity_requested);
	EXPECT_TRUE(!result.capacity_exhausted);
}

TEST_CASE(multiway_parallel_training_fixed_and_dynamic_modes_match_at_focused_worker_counts)
{
	for (const std::uint32_t workers : { 1U, 4U, 8U })
	{
		ParallelTrainingFixture fixed(workers, 256U, 2048U, false, texas::MultiwaySchedulerMode::Fixed);
		ParallelTrainingFixture dynamic(workers, 256U, 2048U, false, texas::MultiwaySchedulerMode::Dynamic);
		ParallelTrainingFixture repeated_dynamic(workers, 256U, 2048U, false, texas::MultiwaySchedulerMode::Dynamic);
		fixed.trainer.run_batches(3U, 32U, 0x77U);
		dynamic.trainer.run_batches(3U, 32U, 0x77U);
		repeated_dynamic.trainer.run_batches(3U, 32U, 0x77U);

		const auto& fixed_status = fixed.trainer.status();
		const auto& dynamic_status = dynamic.trainer.status();
		const auto& repeated_status = repeated_dynamic.trainer.status();
		EXPECT_EQ(fixed_status.trajectories, dynamic_status.trajectories);
		EXPECT_EQ(fixed_status.trajectories, 96U);
		EXPECT_EQ(fixed_status.discarded_trajectories, 0U);
		EXPECT_EQ(fixed_status.discarded_trajectories, dynamic_status.discarded_trajectories);
		EXPECT_EQ(fixed_status.cumulative_worker_delta_entries, dynamic_status.cumulative_worker_delta_entries);
		EXPECT_EQ(fixed_status.merged_stream_fingerprint, dynamic_status.merged_stream_fingerprint);
		EXPECT_EQ(dynamic_status.merged_stream_fingerprint, repeated_status.merged_stream_fingerprint);
		expect_same_storage(fixed.trainer.checkpoint().coordinator, dynamic.trainer.checkpoint().coordinator);
		expect_same_storage(dynamic.trainer.checkpoint().coordinator, repeated_dynamic.trainer.checkpoint().coordinator);
		expect_same_policy_rows(fixed.trainer.export_full_policy(), dynamic.trainer.export_full_policy());
		expect_same_policy_rows(dynamic.trainer.export_full_policy(), repeated_dynamic.trainer.export_full_policy());
	}
}

TEST_CASE(multiway_parallel_training_dynamic_chunk_sizes_match_fixed_merge)
{
	for (const std::uint32_t chunk_size : { 1U, 2U, 4U, 8U, 16U })
	{
		ParallelTrainingFixture fixed(4U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Fixed);
		ParallelTrainingFixture dynamic(4U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Dynamic, chunk_size);
		EXPECT_EQ(dynamic.runner.dynamic_chunk_size(), chunk_size);

		fixed.trainer.run_batches(3U, 32U, 0x77U);
		dynamic.trainer.run_batches(3U, 32U, 0x77U);

		const auto& fixed_status = fixed.trainer.status();
		const auto& dynamic_status = dynamic.trainer.status();
		EXPECT_EQ(dynamic_status.trajectories, fixed_status.trajectories);
		EXPECT_EQ(dynamic_status.discarded_trajectories, 0U);
		EXPECT_EQ(dynamic_status.merged_stream_fingerprint, fixed_status.merged_stream_fingerprint);
		expect_same_storage(fixed.trainer.checkpoint().coordinator, dynamic.trainer.checkpoint().coordinator);
		expect_same_policy_rows(fixed.trainer.export_full_policy(), dynamic.trainer.export_full_policy());
	}
}

TEST_CASE(multiway_parallel_training_all_schedulers_match_across_supported_workers)
{
	ParallelTrainingFixture reference(1U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Fixed, 4U);
	reference.trainer.run_batches(2U, 32U, 0x77U);
	const auto expected = reference.trainer.checkpoint().coordinator;
	const auto expected_policy = reference.trainer.export_full_policy();
	for (const auto mode : { texas::MultiwaySchedulerMode::Fixed, texas::MultiwaySchedulerMode::StaticBlock, texas::MultiwaySchedulerMode::Dynamic })
	{
		for (const auto workers : { 1U, 2U, 4U, 8U, 16U })
		{
			ParallelTrainingFixture fixture(workers, 256U, 2048U, false, mode, 4U);
			fixture.trainer.run_batches(2U, 32U, 0x77U);
			expect_same_storage(expected, fixture.trainer.checkpoint().coordinator);
			expect_same_policy_rows(expected_policy, fixture.trainer.export_full_policy());
			const auto& status = fixture.trainer.status();
			EXPECT_EQ(status.scheduler_mode, mode);
			EXPECT_EQ(status.dynamic_chunk_size, 4U);
			EXPECT_TRUE(status.schedule_fingerprint != 0U);
			EXPECT_EQ(status.worker_trajectory_counts.size(), workers);
		}
	}
}

TEST_CASE(multiway_parallel_training_matches_one_worker_through_sixteen_workers)
{
	ParallelTrainingFixture reference(1U);
	reference.trainer.run_batches(3U, 32U, 0x77U);
	const auto expected = reference.trainer.checkpoint().coordinator;
	const auto expected_policy = reference.trainer.export_full_policy();
	for (const std::uint32_t workers : { 2U, 4U, 8U, 16U })
	{
		ParallelTrainingFixture parallel(workers);
		parallel.trainer.run_batches(3U, 32U, 0x77U);
		expect_same_storage(expected, parallel.trainer.checkpoint().coordinator);
		expect_same_policy_rows(expected_policy, parallel.trainer.export_full_policy());
		const auto& status = parallel.trainer.status();
		EXPECT_EQ(status.trajectories, 96U);
		EXPECT_EQ(status.discarded_trajectories, 0U);
		EXPECT_EQ(status.requested_worker_count, workers);
		EXPECT_EQ(status.effective_worker_count, workers);
		EXPECT_EQ(status.trajectories_per_batch, 32U);
		EXPECT_EQ(status.memory_preflight_estimate_bytes, 123456U);
		EXPECT_TRUE(status.peak_worker_delta_entries <= status.configured_worker_delta_capacity);
		EXPECT_TRUE(status.cumulative_worker_delta_entries >= status.peak_worker_delta_entries);
		EXPECT_TRUE(status.coordinator_wait_nanoseconds > 0U);
		EXPECT_EQ(status.worker_trajectory_counts.size(), workers);
		EXPECT_EQ(status.worker_active_nanoseconds_by_worker.size(), workers);
		std::uint64_t completed_trajectories = 0U;
		for (const auto count : status.worker_trajectory_counts)
			completed_trajectories += count;
		EXPECT_EQ(completed_trajectories, status.trajectories);
		std::uint64_t allocation_count = 0U;
		std::uint64_t allocation_bytes = 0U;
		for (std::size_t worker = 0U; worker < status.worker_allocation_counts.size(); ++worker)
		{
			allocation_count += status.worker_allocation_counts[worker];
			allocation_bytes += status.worker_allocated_bytes[worker];
		}
		EXPECT_EQ(status.memory_ledger.worker_allocation_count, allocation_count);
		EXPECT_EQ(status.memory_ledger.worker_allocation_bytes, allocation_bytes);
		EXPECT_TRUE(status.minimum_worker_active_nanoseconds <= status.maximum_worker_active_nanoseconds);
		EXPECT_TRUE(status.maximum_worker_active_nanoseconds > 0U);
		EXPECT_TRUE(status.barrier_wait_nanoseconds <= status.coordinator_wait_nanoseconds);
	}
}

TEST_CASE(multiway_immutable_compact_training_matches_worker_partitions)
{
	ParallelTrainingFixture reference(1U, 256U, 2048U, true);
	reference.trainer.run_batches(2U, 32U, 0x77U);
	const auto expected = reference.trainer.checkpoint().coordinator;
	const auto expected_policy = reference.trainer.export_full_policy();

	ParallelTrainingFixture parallel(2U, 256U, 2048U, true);
	parallel.trainer.run_batches(2U, 32U, 0x77U);
	expect_same_storage(expected, parallel.trainer.checkpoint().coordinator);
	expect_same_policy_rows(expected_policy, parallel.trainer.export_full_policy());
}

TEST_CASE(multiway_parallel_training_resume_is_exact_at_fixed_worker_count)
{
	ParallelTrainingFixture continuous(16U);
	continuous.trainer.run_batches(2U, 32U, 0x77U);
	const auto midpoint = continuous.trainer.checkpoint();
	continuous.trainer.run_batches(2U, 32U, 0x77U);

	ParallelTrainingFixture resumed(16U);
	resumed.trainer.resume_from_checkpoint(midpoint);
	resumed.trainer.run_batches(2U, 32U, 0x77U);
	expect_same_storage(
		continuous.trainer.checkpoint().coordinator,
		resumed.trainer.checkpoint().coordinator);
}

TEST_CASE(multiway_parallel_training_rejects_checkpoint_from_different_worker_identity)
{
	ParallelTrainingFixture single(1U);
	single.trainer.run_batches(1U, 32U, 0x77U);
	ParallelTrainingFixture parallel(16U);
	EXPECT_THROW(parallel.trainer.resume_from_checkpoint(single.trainer.checkpoint()),
		std::invalid_argument);
}

TEST_CASE(multiway_parallel_runner_reports_true_per_worker_delta_high_water)
{
	ParallelTrainingFixture fixture(16U);
	const auto result = fixture.runner.run(0U, 4U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_EQ(result.minimum_worker_trajectories, 0U);
	EXPECT_EQ(result.maximum_worker_trajectories, 1U);
	EXPECT_TRUE(result.maximum_worker_delta_entries <= result.delta_entries_merged);
	EXPECT_TRUE(result.maximum_worker_delta_entries < 2048U);
	EXPECT_TRUE(result.coordinator_wait_nanoseconds > 0U);
	EXPECT_EQ(result.worker_trajectory_counts.size(), 16U);
	EXPECT_EQ(result.worker_active_nanoseconds_by_worker.size(), 16U);
	EXPECT_TRUE(result.minimum_worker_active_nanoseconds <= result.maximum_worker_active_nanoseconds);
}

TEST_CASE(multiway_parallel_runner_small_batch_waits_only_for_active_workers)
{
	ParallelTrainingFixture fixture(16U);
	const auto result = fixture.runner.run(0U, 1U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_EQ(result.minimum_worker_trajectories, 0U);
	EXPECT_EQ(result.maximum_worker_trajectories, 1U);
	EXPECT_EQ(result.trajectories_attempted, 1U);
	EXPECT_EQ(result.worker_trajectory_counts.size(), 16U);
	EXPECT_EQ(result.worker_trajectory_counts[0U], 1U);
	const auto sequenced_phase_ns = result.prepare_phase_nanoseconds
		+ result.dispatch_wait_phase_nanoseconds + result.collect_phase_nanoseconds
		+ result.validation_phase_nanoseconds + result.coordinator_admission_nanoseconds
		+ result.merge_nanoseconds + result.finalize_phase_nanoseconds;
	EXPECT_TRUE(sequenced_phase_ns <= result.batch_elapsed_nanoseconds);
}

TEST_CASE(multiway_dynamic_scheduler_exercises_skewed_chunk_assignment)
{
	ParallelTrainingFixture fixture(4U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Dynamic);
	const auto result = fixture.runner.run(0U, 9U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_EQ(result.trajectories_attempted, 9U);
	EXPECT_EQ(result.trajectories_discarded, 0U);
	EXPECT_TRUE(result.maximum_worker_trajectories > result.minimum_worker_trajectories);
	EXPECT_EQ(result.worker_trajectory_counts.size(), 4U);
	EXPECT_EQ(result.worker_scheduler_claim_nanoseconds_by_worker.size(), 4U);
	std::uint64_t scheduler_claim_total = 0U;
	for (const auto value : result.worker_scheduler_claim_nanoseconds_by_worker)
		scheduler_claim_total += value;
	EXPECT_EQ(scheduler_claim_total, result.worker_scheduler_claim_nanoseconds);
}

TEST_CASE(multiway_parallel_runner_joins_deliberately_skewed_workers_at_the_barrier)
{
	ParallelTrainingFixture fixture(4U);
	SkewedLeafGate gate;
	fixture.evaluator = { skewed_completion_leaf, &gate };
	std::atomic<bool> runner_finished{ false };
	std::exception_ptr runner_error;
	texas::MultiwayRootBatchResult result;
	std::thread runner_thread([&] {
		try
		{
			result = fixture.runner.run(0U, 4U, 0x77U);
		}
		catch (...)
		{
			runner_error = std::current_exception();
		}
		runner_finished.store(true, std::memory_order_release);
	});
	WorkerRunReleaseGuard release_guard{ gate.release_delayed_worker, runner_thread };
	const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while ((!gate.delayed_worker_entered.load(std::memory_order_acquire) ||
			!gate.other_worker_reached_leaf.load(std::memory_order_acquire)) &&
		!runner_finished.load(std::memory_order_acquire) &&
		std::chrono::steady_clock::now() < wait_deadline)
		std::this_thread::yield();
	while (fixture.runner.completed_worker_count() == 0U &&
		!runner_finished.load(std::memory_order_acquire) &&
		std::chrono::steady_clock::now() < wait_deadline)
		std::this_thread::yield();
	const auto delayed_worker_entered = gate.delayed_worker_entered.load(std::memory_order_acquire);
	const auto other_worker_reached_leaf = gate.other_worker_reached_leaf.load(std::memory_order_acquire);
	const auto runner_finished_while_held = runner_finished.load(std::memory_order_acquire);
	const auto another_worker_completed_while_held = fixture.runner.completed_worker_count() != 0U;
	gate.release_delayed_worker.store(true, std::memory_order_release);
	runner_thread.join();
	EXPECT_TRUE(delayed_worker_entered);
	EXPECT_TRUE(other_worker_reached_leaf);
	EXPECT_TRUE(another_worker_completed_while_held);
	EXPECT_TRUE(!runner_finished_while_held);
	EXPECT_TRUE(runner_error == nullptr);
	EXPECT_TRUE(result.clean);
	EXPECT_EQ(result.worker_trajectory_counts.size(), 4U);
}

TEST_CASE(multiway_parallel_runner_reports_affinity_fallback_and_resolved_processors)
{
	ParallelTrainingFixture fixture(
		2U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Fixed,
		texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE, true);
	const auto result = fixture.runner.run(0U, 8U, 0x77U);
	const auto repeated = fixture.runner.run(8U, 8U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_TRUE(repeated.clean);
	EXPECT_TRUE(result.affinity_requested);
	EXPECT_TRUE(repeated.affinity_requested);
	EXPECT_EQ(repeated.worker_requested_processor.size(), 2U);
	EXPECT_EQ(repeated.worker_resolved_processor.size(), 2U);
	EXPECT_EQ(repeated.worker_affinity_masks.size(), 2U);
	EXPECT_EQ(repeated.worker_affinity_succeeded.size(), 2U);
	for (std::size_t worker = 0U; worker < repeated.worker_affinity_succeeded.size(); ++worker)
	{
		if (repeated.worker_affinity_succeeded[worker] != 0U)
		{
			EXPECT_TRUE(repeated.worker_requested_processor[worker] != 0xffffffffU);
			EXPECT_TRUE(repeated.worker_resolved_processor[worker] != 0xffffffffU);
			EXPECT_EQ(repeated.worker_requested_processor[worker], repeated.worker_resolved_processor[worker]);
		}
	}
}

TEST_CASE(multiway_parallel_runner_profiles_traversal_hot_stages)
{
	ParallelTrainingFixture fixture(
		1U, 256U, 2048U, true, texas::MultiwaySchedulerMode::Fixed,
		texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE, false,
		texas::MultiwaySearchProfileMode::Checkpoints);
	const auto result = fixture.runner.run(0U, 8U, 0x77U);
	EXPECT_TRUE(result.clean);
	EXPECT_EQ(result.worker_profiles.size(), 1U);
	const auto& profile = result.worker_profiles[0U];
	EXPECT_TRUE(profile.profiled());
	EXPECT_TRUE(profile.checkpoint(texas::MultiwaySearchProfileStage::ActionMenuGeneration).calls > 0U);
	EXPECT_TRUE(profile.checkpoint(texas::MultiwaySearchProfileStage::RowLookup).calls > 0U);
	EXPECT_TRUE(profile.checkpoint(texas::MultiwaySearchProfileStage::ContinuationLeaf).calls > 0U);
}

TEST_CASE(multiway_parallel_profile_collection_preserves_solver_state)
{
	ParallelTrainingFixture unprofiled(1U);
	ParallelTrainingFixture profiled(
		1U, 256U, 2048U, false, texas::MultiwaySchedulerMode::Fixed,
		texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE, false,
		texas::MultiwaySearchProfileMode::Checkpoints);
	unprofiled.trainer.run_batches(2U, 32U, 0x77U);
	profiled.trainer.run_batches(2U, 32U, 0x77U);

	expect_same_storage(
		unprofiled.trainer.checkpoint().coordinator,
		profiled.trainer.checkpoint().coordinator);
}

TEST_CASE(multiway_training_status_exposes_latest_batch_measurements)
{
	ParallelTrainingFixture fixture(
		1U, 256U, 2048U, true, texas::MultiwaySchedulerMode::Fixed,
		texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE, false,
		texas::MultiwaySearchProfileMode::Checkpoints);
	fixture.trainer.run_batches(1U, 8U, 0x77U);
	const auto& status = fixture.trainer.status();

	EXPECT_TRUE(status.last_batch_elapsed_nanoseconds > 0U);
	EXPECT_TRUE(status.last_batch_profile.profiled());
	EXPECT_TRUE(status.last_batch_profile.checkpoint(
		texas::MultiwaySearchProfileStage::RowLookup).calls > 0U);
	EXPECT_TRUE(status.last_batch_profile.checkpoint(
		texas::MultiwaySearchProfileStage::ActionMenuGeneration).calls > 0U);
	EXPECT_TRUE(status.last_batch_profile.checkpoint(
		texas::MultiwaySearchProfileStage::PublicGraphAdmission).calls > 0U);
	EXPECT_TRUE(status.last_batch_profile.checkpoint(
		texas::MultiwaySearchProfileStage::DeltaMerge).calls > 0U);
}

TEST_CASE(multiway_blueprint_training_telemetry_retention_is_bounded)
{
	ParallelTrainingFixture fixture(1U);
	fixture.trainer.run_batches(260U, 1U, 0x77U);
	EXPECT_EQ(fixture.trainer.status().admitted_rows_per_batch.size(), 256U);
	EXPECT_EQ(fixture.trainer.status().admitted_rows_per_batch.back(),
		fixture.trainer.status().admitted_rows);
}

TEST_CASE(multiway_parallel_runner_propagates_worker_exceptions_and_joins)
{
	ParallelTrainingFixture fixture(4U, 1U);
	EXPECT_THROW(fixture.runner.run(0U, 4U, 0x77U), std::length_error);
}

TEST_CASE(multiway_parallel_runner_reports_worker_capacity_discards)
{
	ParallelTrainingFixture fixture(4U, 256U, 1U);
	const auto result = fixture.runner.run(0U, 8U, 0x77U);
	EXPECT_TRUE(!result.clean);
	EXPECT_TRUE(result.trajectories_discarded > 0U);
	EXPECT_TRUE(result.maximum_worker_delta_entries <= 1U);
}

TEST_CASE(multiway_topology_synthetic_records_have_unique_logical_identity)
{
	texas::solver::multiway::MultiwayWorkerTopologyRecord second;
	second.processor_group = 1U;
	second.logical_processor_index = 3U;
	texas::solver::multiway::MultiwayWorkerTopologyRecord first;
	first.processor_group = 0U;
	first.logical_processor_index = 7U;

	const auto inventory = texas::solver::multiway::make_multiway_worker_topology(
		{ second, first });
	EXPECT_EQ(inventory.processors.size(), 2U);
	EXPECT_TRUE(inventory.processors[0U].logical_processor_identity() != inventory.processors[1U].logical_processor_identity());
	EXPECT_TRUE(inventory.find(0U, 7U) != nullptr);
	EXPECT_TRUE(inventory.find(1U, 3U) != nullptr);
	EXPECT_TRUE(inventory.find(0U, 3U) == nullptr);

	second.logical_processor_index = 7U;
	second.processor_group = 0U;
	EXPECT_THROW(
		texas::solver::multiway::make_multiway_worker_topology({ first, second }),
		std::invalid_argument);
}

TEST_CASE(multiway_topology_synthetic_records_distinguish_physical_core_and_smt_sibling)
{
	texas::solver::multiway::MultiwayWorkerTopologyRecord sibling_zero;
	sibling_zero.logical_processor_index = 4U;
	sibling_zero.physical_core_id = 12U;
	sibling_zero.smt_sibling_index = 0U;
	texas::solver::multiway::MultiwayWorkerTopologyRecord sibling_one = sibling_zero;
	sibling_one.logical_processor_index = 5U;
	sibling_one.smt_sibling_index = 1U;
	texas::solver::multiway::MultiwayWorkerTopologyRecord other_core = sibling_zero;
	other_core.logical_processor_index = 6U;
	other_core.physical_core_id = 13U;
	other_core.smt_sibling_index = 0U;

	const auto inventory = texas::solver::multiway::make_multiway_worker_topology(
		{ sibling_one, other_core, sibling_zero });
	EXPECT_EQ(inventory.processors[0U].physical_core_id, 12U);
	EXPECT_EQ(inventory.processors[1U].physical_core_id, 12U);
	EXPECT_EQ(inventory.processors[0U].smt_sibling_index, 0U);
	EXPECT_EQ(inventory.processors[1U].smt_sibling_index, 1U);
	EXPECT_TRUE(inventory.processors[0U].physical_core_id != inventory.processors[2U].physical_core_id);
}

TEST_CASE(multiway_topology_synthetic_records_preserve_numa_and_cache_domain_facts)
{
	texas::solver::multiway::MultiwayWorkerTopologyRecord record;
	record.processor_group = 2U;
	record.logical_processor_index = 9U;
	record.numa_node_id = 4U;
	record.cache_domain_id = 17U;

	const auto inventory = texas::solver::multiway::make_multiway_worker_topology({ record });
	const auto* found = inventory.find(2U, 9U);
	EXPECT_TRUE(found != nullptr);
	EXPECT_EQ(found->numa_node_id, 4U);
	EXPECT_EQ(found->cache_domain_id, 17U);
	EXPECT_TRUE(!inventory.has_complete_windows_topology());
}

TEST_CASE(multiway_topology_fallback_keeps_only_unique_logical_identities)
{
	const auto inventory = texas::solver::multiway::make_multiway_worker_topology_fallback(3U);
	EXPECT_TRUE(inventory.is_fallback());
	EXPECT_EQ(inventory.processors.size(), 3U);
	for (std::uint16_t logical = 0U; logical < 3U; ++logical)
	{
		const auto* record = inventory.find(0U, logical);
		EXPECT_TRUE(record != nullptr);
		EXPECT_EQ(record->cpu_set_id, texas::solver::multiway::kMultiwayUnknownTopologyId);
		EXPECT_EQ(record->physical_core_id, texas::solver::multiway::kMultiwayUnknownTopologyId);
		EXPECT_EQ(record->smt_sibling_index,
			texas::solver::multiway::kMultiwayUnknownTopologyIndex);
		EXPECT_EQ(record->numa_node_id,
			texas::solver::multiway::kMultiwayUnknownTopologyIndex);
		EXPECT_EQ(record->cache_domain_id,
			texas::solver::multiway::kMultiwayUnknownTopologyIndex);
	}
}

TEST_CASE(multiway_placement_os_default_does_not_request_affinity)
{
	using namespace texas::solver::multiway;
	const auto inventory = make_multiway_worker_topology({ MultiwayWorkerTopologyRecord{ 1U, 0U, 0U, 10U, 0U },
		MultiwayWorkerTopologyRecord{ 2U, 0U, 1U, 10U, 1U } });
	const auto plan = resolve_multiway_worker_placement(
		inventory, 2U, MultiwayWorkerPlacementPolicy::OsDefault, 0U);
	EXPECT_EQ(plan.requested.size(), 0U);
	EXPECT_EQ(plan.resolved_worker_count, 0U);
}

TEST_CASE(multiway_placement_physical_policies_use_unique_cores_before_siblings)
{
	using namespace texas::solver::multiway;
	std::vector<MultiwayWorkerTopologyRecord> records;
	for (std::uint16_t core = 10U; core < 14U; ++core)
	{
		for (std::uint16_t sibling = 0U; sibling < 2U; ++sibling)
		{
			records.push_back(MultiwayWorkerTopologyRecord{
				static_cast<std::uint32_t>(core * 2U + sibling), 0U,
				static_cast<std::uint16_t>((core - 10U) * 2U + sibling), core, sibling, 0U, core / 2U });
		}
	}
	const auto inventory = make_multiway_worker_topology(std::move(records));
	for (const auto policy : { MultiwayWorkerPlacementPolicy::PhysicalCompact,
			 MultiwayWorkerPlacementPolicy::PhysicalSpread, MultiwayWorkerPlacementPolicy::CpuSetHint,
			 MultiwayWorkerPlacementPolicy::DiagnosticHardAffinity })
	{
		const auto plan = resolve_multiway_worker_placement(inventory, 4U, policy, kMultiwayUnknownTopologyId);
		EXPECT_EQ(plan.requested.size(), 4U);
		for (std::size_t first = 0U; first < plan.requested.size(); ++first)
			for (std::size_t second = first + 1U; second < plan.requested.size(); ++second)
				EXPECT_TRUE(plan.requested[first].physical_core_id != plan.requested[second].physical_core_id);

		const auto with_siblings = resolve_multiway_worker_placement(inventory, 6U, policy, kMultiwayUnknownTopologyId);
		EXPECT_EQ(with_siblings.requested.size(), 6U);
		EXPECT_EQ(with_siblings.requested[4U].physical_core_id, with_siblings.requested[0U].physical_core_id);
	}
}

TEST_CASE(multiway_placement_coordinator_reserves_entire_physical_core)
{
	using namespace texas::solver::multiway;
	const auto inventory = make_multiway_worker_topology({ MultiwayWorkerTopologyRecord{ 100U, 0U, 0U, 10U, 0U },
		MultiwayWorkerTopologyRecord{ 101U, 0U, 1U, 10U, 1U },
		MultiwayWorkerTopologyRecord{ 102U, 0U, 2U, 11U, 0U },
		MultiwayWorkerTopologyRecord{ 103U, 0U, 3U, 11U, 1U },
		MultiwayWorkerTopologyRecord{ 104U, 0U, 4U, 12U, 0U },
		MultiwayWorkerTopologyRecord{ 105U, 0U, 5U, 12U, 1U } });
	const auto plan = resolve_multiway_worker_placement(
		inventory, 2U, MultiwayWorkerPlacementPolicy::PhysicalCompact,
		inventory.processors[0U].logical_processor_identity());
	EXPECT_TRUE(plan.coordinator_reserved);
	EXPECT_EQ(plan.coordinator_physical_core_id, 10U);
	EXPECT_EQ(plan.requested.size(), 2U);
	for (const auto& record : plan.requested)
		EXPECT_TRUE(record.physical_core_id != 10U);
}

TEST_CASE(multiway_placement_fallback_is_deterministic_without_physical_identity)
{
	using namespace texas::solver::multiway;
	const auto inventory = make_multiway_worker_topology_fallback(4U);
	const auto plan = resolve_multiway_worker_placement(
		inventory, 3U, MultiwayWorkerPlacementPolicy::PhysicalCompact, 0U);
	EXPECT_TRUE(!plan.topology_available);
	EXPECT_EQ(plan.requested.size(), 3U);
	EXPECT_EQ(plan.requested[0U].logical_processor_index, 1U);
	EXPECT_EQ(plan.requested[1U].logical_processor_index, 2U);
	EXPECT_EQ(plan.requested[2U].logical_processor_index, 3U);
	for (const auto& record : plan.requested)
		EXPECT_EQ(record.physical_core_id, kMultiwayUnknownTopologyId);
}

TEST_CASE(multiway_placement_reports_cpu_set_and_hard_affinity_requests)
{
	using namespace texas::solver::multiway;
	const auto inventory = make_multiway_worker_topology({ MultiwayWorkerTopologyRecord{ 50U, 0U, 0U, 10U, 0U },
		MultiwayWorkerTopologyRecord{ 51U, 0U, 1U, 11U, 0U },
		MultiwayWorkerTopologyRecord{ 52U, 0U, 2U, 12U, 0U } });
	const auto cpu_sets = resolve_multiway_worker_placement(
		inventory, 2U, MultiwayWorkerPlacementPolicy::CpuSetHint, kMultiwayUnknownTopologyId);
	const auto hard_affinity = resolve_multiway_worker_placement(
		inventory, 2U, MultiwayWorkerPlacementPolicy::DiagnosticHardAffinity, kMultiwayUnknownTopologyId);
	EXPECT_EQ(cpu_sets.requested[0U].cpu_set_id, 50U);
	EXPECT_EQ(hard_affinity.requested[0U].physical_core_id, 10U);
	EXPECT_TRUE(std::string(multiway_worker_placement_policy_name(cpu_sets.policy)) == "cpu-set-hint");
	EXPECT_TRUE(std::string(multiway_worker_placement_policy_name(hard_affinity.policy)) == "diagnostic-hard-affinity");
}

TEST_CASE(multiway_blueprint_training_retains_failed_batch_telemetry_without_committing_it)
{
	ParallelTrainingFixture fixture(4U, 256U, 1U, true);
	const auto before = fixture.coordinator.checkpoint();
	EXPECT_THROW(fixture.trainer.run_batches(1U, 8U, 0x77U), std::runtime_error);
	const auto& status = fixture.trainer.status();
	EXPECT_EQ(status.batches, 0U);
	EXPECT_EQ(status.trajectories, 0U);
	EXPECT_TRUE(status.failed_batch_available);
	EXPECT_EQ(status.failed_batch.trajectories_attempted, 8U);
	EXPECT_TRUE(status.failed_batch.trajectories_discarded > 0U);
	EXPECT_TRUE(status.failed_batch.capacity_exhausted);
	EXPECT_TRUE(status.failed_batch.regret_delta_capacity_exhausted);
	EXPECT_TRUE(status.failed_batch.worker_trajectory_counts.size() == 4U);
	const auto after = fixture.coordinator.checkpoint();
	EXPECT_EQ(after.storage.shapes.size(), before.storage.shapes.size());
	for (std::size_t index = 0U; index < before.storage.shapes.size(); ++index)
	{
		EXPECT_EQ(after.storage.shapes[index].infoset, before.storage.shapes[index].infoset);
		EXPECT_EQ(after.storage.shapes[index].bucket_count, before.storage.shapes[index].bucket_count);
		EXPECT_EQ(after.storage.shapes[index].action_count, before.storage.shapes[index].action_count);
	}
	EXPECT_EQ(after.storage.regrets, before.storage.regrets);
	EXPECT_EQ(after.storage.strategy_sums, before.storage.strategy_sums);
	EXPECT_EQ(after.storage.compact_regrets, before.storage.compact_regrets);
	EXPECT_EQ(after.storage.compact_strategy_masses, before.storage.compact_strategy_masses);
	EXPECT_EQ(after.terminal_visits, before.terminal_visits);
	EXPECT_EQ(after.leaf_visits, before.leaf_visits);
}

TEST_CASE(multiway_parallel_training_scaling_smoke)
{
	const auto* value = std::getenv("TEXASSOLVER_PARALLEL_SMOKE_BATCHES");
	const auto batches = value == nullptr || *value == '\0' ? 20U : std::stoull(value);
	for (const std::uint32_t workers : { 1U, 2U, 4U, 8U, 16U })
	{
		ParallelTrainingFixture fixture(workers);
		fixture.trainer.run_batches(1U, 32U, 0x77U);
		const auto started = std::chrono::steady_clock::now();
		fixture.trainer.run_batches(batches, 32U, 0x77U);
		const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now() - started)
								 .count();
		std::cout << "workers=" << workers
				  << " trajectories=" << batches * 32U
				  << " elapsed_nanoseconds=" << elapsed
				  << " trajectories_per_second="
				  << (elapsed == 0 ? 0.0 : static_cast<double>(batches * 32U) * 1.0e9 / static_cast<double>(elapsed)) << '\n';
	}
}
