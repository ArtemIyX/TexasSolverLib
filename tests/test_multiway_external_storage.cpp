#include "solver/multiway/engine/multiway_external_storage.hpp"
#include "solver/multiway/engine/multiway_compact_storage.hpp"
#include "solver/multiway/engine/multiway_memory.hpp"
#include "solver/multiway/engine/multiway_solver.hpp"
#include "solver/multiway/abstraction/multiway_action_abstraction.hpp"
#include "solver/multiway/abstraction/multiway_public_builder.hpp"
#include "core/fingerprint.hpp"
#include "test_harness.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace
{
	class TestDirectory
	{
	public:
		TestDirectory()
		{
			static std::atomic<std::uint32_t> next{ 0U };
			const auto root = std::filesystem::temp_directory_path();
			for (;;)
			{
				path_ = root / ("texassolver_external_store_" + std::to_string(next.fetch_add(1U)));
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
		const std::filesystem::path& path() const noexcept { return path_; }

	private:
		std::filesystem::path path_;
	};

	constexpr std::uint8_t card(std::uint8_t rank, std::uint8_t suit)
	{
		return texas::card_to_int(rank, suit);
	}

	texas::MultiwayRootSnapshot external_test_root()
	{
		texas::MultiwayGameConfig game;
		game.starting_stacks = { 1000, 1000 };
		game.initial_contributions = { 0, 0 };
		game.initial_street_contributions = { 0, 0 };
		game.first_player = 0;
		const auto betting = texas::MultiwayState::initial(game).snapshot();
		const std::vector<texas::MultiwayActionDescriptor> actions = {
			{ texas::MultiwayAction::Check, 0, 0, 9001 },
			{ texas::MultiwayAction::Bet, 1, 100, 9001 },
			{ texas::MultiwayAction::AllIn, 2, 1000, 9001 },
		};
		texas::MultiwayRootSnapshot root;
		root.public_state = texas::MultiwayPublicBuilder::make_root(
			betting, { card(2, 0), card(7, 1), card(9, 2) }, actions);
		root.root_infoset = { root.public_state.id, 0 };
		root.seat_order = { 0, 1 };
		root.odd_chip_first_seat = 0;
		root.private_ranges.board = { card(2, 0), card(7, 1), card(9, 2) };
		texas::MultiwayWeightedHole first;
		first.hole = { card(14, 0), card(13, 0) };
		first.weight = 1.0;
		texas::MultiwayWeightedHole second;
		second.hole = { card(12, 0), card(11, 0) };
		second.weight = 1.0;
		root.private_ranges.ranges = { { first }, { second } };
		root.action_abstraction_version = 7U;
		root.leaf_model_version = 11U;
		return root;
	}

	texas::solver::multiway::MultiwayExternalStorageConfig config(const std::filesystem::path& path)
	{
		return { path, 4096U, 4096U, 4096U, 2U, 8192U, 1U, false };
	}

	void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value)
	{
		for (unsigned shift = 0U; shift < 32U; shift += 8U)
			bytes.push_back(static_cast<std::uint8_t>(value >> shift));
	}

	void append_u64(std::vector<std::uint8_t>& bytes, std::uint64_t value)
	{
		for (unsigned shift = 0U; shift < 64U; shift += 8U)
			bytes.push_back(static_cast<std::uint8_t>(value >> shift));
	}

	void write_empty_component_manifests(const std::filesystem::path& directory,
		const texas::solver::multiway::MultiwayExternalGenerationManifest& generation)
	{
		const std::array<std::pair<const char*, std::uint64_t>, 3U> components = { {
			{ "catalog", generation.catalog_generation },
			{ "rows", generation.row_generation },
			{ "pages", generation.page_generation },
		} };
		for (const auto& component : components)
		{
			const auto component_directory = directory / component.first;
			std::filesystem::create_directories(component_directory);
			std::vector<std::uint8_t> bytes{ 'T', 'X', 'M', 'W', 'E', 'X', 'T', '1' };
			append_u32(bytes, 1U);
			append_u32(bytes, 8U);
			append_u64(bytes, component.second);
			append_u64(bytes, 0U);
			append_u64(bytes, generation.committed_batch_number);
			auto hash = texas::core::fingerprint::FNV1A_OFFSET;
			for (const auto byte : bytes)
				texas::core::fingerprint::append_u8(hash, byte);
			append_u64(bytes, texas::core::fingerprint::finish(hash));
			std::ofstream output(component_directory / "CURRENT", std::ios::binary);
			output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			if (!output)
				throw std::runtime_error("test component manifest cannot be written");
		}
	}

	std::vector<texas::solver::multiway::MultiwayExternalRecord> records(std::uint64_t start)
	{
		using texas::solver::multiway::MultiwayExternalRecord;
		return { { start, { static_cast<std::uint8_t>(start), 0xa5U, 0x5aU, 0xffU } },
			{ start + 2U, { static_cast<std::uint8_t>(start + 2U), 0xa5U, 0x5aU, 0xffU } } };
	}

	std::uint64_t external_tree_bytes(const std::filesystem::path& root)
	{
		std::uint64_t result = 0U;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
			if (entry.is_regular_file())
				result += entry.file_size();
		return result;
	}

	std::pair<std::uint64_t, std::uint64_t> row_directory_collision(std::size_t slots)
	{
		std::vector<std::uint64_t> first_by_slot(slots, 0U);
		for (std::uint64_t state_id = 1U; state_id < 100000U; ++state_id)
		{
			auto hash = state_id;
			hash ^= hash >> 30U;
			hash *= 0xbf58476d1ce4e5b9ULL;
			hash ^= hash >> 27U;
			hash *= 0x94d049bb133111ebULL;
			hash ^= hash >> 31U;
			const auto slot = static_cast<std::size_t>(hash % slots);
			if (first_by_slot[slot] != 0U)
				return { first_by_slot[slot], state_id };
			first_by_slot[slot] = state_id;
		}
		throw std::runtime_error("test could not find a row-directory collision");
	}

#pragma pack(push, 8)
	struct OrderedRecordCapture
	{
		std::vector<std::uint64_t> keys;
		std::vector<std::vector<std::uint8_t>> payloads;
		std::size_t stop_after = std::numeric_limits<std::size_t>::max();
	};
#pragma pack(pop)

#pragma pack(push, 8)
	struct OrderedRowCapture
	{
		std::vector<std::uint64_t> state_ids;
		std::vector<std::int32_t> seats;
		std::vector<texas::solver::multiway::MultiwayExternalRowMetadata> rows;
	};
#pragma pack(pop)

	bool capture_ordered_record(void* context, std::uint64_t key,
		const std::uint8_t* payload, std::size_t payload_size)
	{
		auto& capture = *static_cast<OrderedRecordCapture*>(context);
		capture.keys.push_back(key);
		capture.payloads.emplace_back(payload, payload + payload_size);
		return capture.keys.size() < capture.stop_after;
	}

	bool capture_ordered_row(void* context,
		const texas::solver::multiway::MultiwayExternalRowBinding& binding)
	{
		auto& capture = *static_cast<OrderedRowCapture*>(context);
		capture.state_ids.push_back(binding.public_state().value);
		capture.seats.push_back(binding.seat());
		capture.rows.push_back({ binding.bucket_count(), binding.action_count(),
			binding.first_page_id(), binding.page_count() });
		return true;
	}
} // namespace

TEST_CASE(multiway_external_publication_observer_reports_exact_run_size)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
#pragma pack(push, 8)
	struct Capture
	{
		MultiwayExternalRecordStore* store;
		std::array<std::uint64_t, 4U> values{};
	} capture{ &store, {} };
#pragma pack(pop)
	store.set_publication_observer([](void* context, std::uint32_t component,
									   std::uint64_t generation, std::uint64_t batch, std::uint64_t count) {
		auto& result = *static_cast<Capture*>(context);
		result.values = { component, generation, batch, count };
		if (result.store->generation() != generation)
			throw std::runtime_error("observer saw the wrong published generation");
	},
		&capture, 2U);
	store.append_batch(1U, 0x123U, records(10U));
	EXPECT_EQ(capture.values, (std::array<std::uint64_t, 4U>{ 2U, 1U, 1U, 2U }));
	const auto stats = store.stats();
	EXPECT_EQ(stats.publications, 1U);
	EXPECT_EQ(stats.published_records, 2U);
	EXPECT_EQ(stats.run_count, 1U);
}

TEST_CASE(multiway_external_record_store_lookup_timing_is_opt_in_and_counts_cache_outcomes)
{
	using namespace texas::solver::multiway;
	TestDirectory profiled_directory;
	TestDirectory default_directory;
	auto profiled_config = config(profiled_directory.path());
	profiled_config.profile_row_lookups = true;
	MultiwayExternalRecordStore profiled_store(profiled_config, 4U);
	MultiwayExternalRecordStore default_store(config(default_directory.path()), 4U);
	const auto batch = records(10U);
	profiled_store.append_batch(1U, 123U, batch);
	default_store.append_batch(1U, 123U, batch);
	const std::array<std::uint64_t, 6U> queries = { 10U, 10U, 11U, 11U, 12U, 13U };
	for (const auto key : queries)
	{
		std::vector<std::uint8_t> profiled_payload;
		std::vector<std::uint8_t> default_payload;
		const auto profiled_found = profiled_store.lookup(key, profiled_payload);
		const auto default_found = default_store.lookup(key, default_payload);
		EXPECT_EQ(profiled_found, default_found);
		EXPECT_EQ(profiled_payload.size(), default_payload.size());
		for (std::size_t index = 0U; index < profiled_payload.size(); ++index)
			EXPECT_EQ(profiled_payload[index], default_payload[index]);
	}
	const auto profiled_stats = profiled_store.stats();
	const auto default_stats = default_store.stats();
	EXPECT_EQ(profiled_stats.lookups, 6U);
	EXPECT_EQ(profiled_stats.cache_hits, 2U);
	EXPECT_EQ(profiled_stats.positive_cache_hits, 1U);
	EXPECT_EQ(profiled_stats.negative_cache_hits, 1U);
	EXPECT_EQ(profiled_stats.cache_misses, 4U);
	EXPECT_EQ(profiled_stats.run_checks, default_stats.run_checks);
	EXPECT_EQ(profiled_stats.lookups, default_stats.lookups);
	EXPECT_EQ(profiled_stats.cache_hits, default_stats.cache_hits);
	EXPECT_EQ(profiled_stats.positive_cache_hits, default_stats.positive_cache_hits);
	EXPECT_EQ(profiled_stats.negative_cache_hits, default_stats.negative_cache_hits);
	EXPECT_EQ(profiled_stats.cache_misses, default_stats.cache_misses);
	EXPECT_EQ(default_stats.lookup_nanoseconds, 0U);
}

TEST_CASE(multiway_external_row_lookup_detail_is_opt_in_and_counts_run_io)
{
	using namespace texas::solver::multiway;
	TestDirectory profiled_directory;
	TestDirectory default_directory;
	auto profiled_config = config(profiled_directory.path());
	profiled_config.profile_row_lookup_detail = true;
	MultiwayExternalRecordStore profiled_store(profiled_config, 4U);
	MultiwayExternalRecordStore default_store(config(default_directory.path()), 4U);
	const auto batch = records(10U);
	profiled_store.append_batch(1U, 123U, batch);
	default_store.append_batch(1U, 123U, batch);
	const std::array<std::uint64_t, 3U> queries = { 10U, 10U, 11U };
	std::array<std::uint8_t, 4U> profiled_payload{};
	std::array<std::uint8_t, 4U> default_payload{};
	for (const auto key : queries)
	{
		const auto profiled_found = profiled_store.lookup_detailed(key,
			profiled_payload.data(), profiled_payload.size());
		const auto default_found = default_store.lookup_detailed(key,
			default_payload.data(), default_payload.size());
		EXPECT_EQ(profiled_found, default_found);
		EXPECT_EQ(profiled_payload, default_payload);
	}
	const auto profiled_stats = profiled_store.stats();
	const auto default_stats = default_store.stats();
	EXPECT_EQ(profiled_stats.lookups, 3U);
	EXPECT_EQ(profiled_stats.row_lookup_detail_calls, 3U);
	EXPECT_TRUE(profiled_stats.row_index_opens > 0U);
	EXPECT_TRUE(profiled_stats.row_index_reads > 0U);
	EXPECT_TRUE(profiled_stats.row_data_opens > 0U);
	EXPECT_TRUE(profiled_stats.row_data_reads > 0U);
	EXPECT_EQ(profiled_stats.row_data_reads, 1U);
	EXPECT_TRUE(profiled_stats.row_requested_read_bytes >= 4U);
	EXPECT_EQ(default_stats.row_lookup_detail_calls, 0U);
	EXPECT_EQ(default_stats.row_index_opens, 0U);
	EXPECT_EQ(default_stats.row_data_reads, 0U);
}

TEST_CASE(multiway_external_row_detail_aggregates_cumulative_profile_deltas)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto store_config = config(directory.path());
	store_config.profile_row_lookup_detail = true;
	MultiwayExternalRecordStore store(store_config, 4U);
	store.append_batch(1U, 123U, records(10U));
	MultiwayExternalRecordLookupProfile profile{};
	std::array<std::uint8_t, 4U> payload{};
	EXPECT_TRUE(store.lookup_profiled(10U, payload.data(), payload.size(), profile));
	EXPECT_TRUE(store.lookup_profiled(10U, payload.data(), payload.size(), profile));
	const auto stats = store.stats();
	EXPECT_EQ(stats.row_lookup_detail_calls, 2U);
	EXPECT_EQ(stats.row_index_opens, profile.index_opens);
	EXPECT_EQ(stats.row_index_reads, profile.index_reads);
	EXPECT_EQ(stats.row_data_reads, profile.data_reads);
	EXPECT_EQ(stats.row_requested_read_bytes, profile.requested_bytes);
}

TEST_CASE(multiway_external_row_lookup_detail_separates_scalar_and_bulk_search_work)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto store_config = config(directory.path());
	store_config.cache_bytes = 64U * 1024U;
	store_config.profile_row_lookup_detail = true;
	MultiwayExternalRecordStore store(store_config, 4U);
	store.append_batch(1U, 111U, { { 10U, { 10U, 1U, 2U, 3U } }, { 12U, { 12U, 1U, 2U, 3U } } });
	store.append_batch(2U, 222U, { { 20U, { 20U, 1U, 2U, 3U } }, { 22U, { 22U, 1U, 2U, 3U } } });
	std::array<std::uint8_t, 4U> payload{};
	EXPECT_TRUE(store.lookup_detailed(20U, payload.data(), payload.size()));
	EXPECT_TRUE(store.lookup_detailed(20U, payload.data(), payload.size()));
	EXPECT_TRUE(!store.lookup_detailed(11U, payload.data(), payload.size()));

	std::vector<std::uint64_t> visited;
	const auto visitor = [](void* context, std::uint64_t key,
		const std::uint8_t*, std::size_t) -> bool {
		static_cast<std::vector<std::uint64_t>*>(context)->push_back(key);
		return true;
	};
	EXPECT_TRUE(store.visit_matching_records({ 10U, 11U, 21U, 22U, 25U }, visitor, &visited));
	EXPECT_EQ(visited.size(), 2U);
	EXPECT_EQ(visited[0], 10U);
	EXPECT_EQ(visited[1], 22U);

	const auto stats = store.stats();
	EXPECT_EQ(stats.row_lookup_detail_calls, 3U);
	EXPECT_EQ(stats.row_scalar_cache_hits, 1U);
	EXPECT_EQ(stats.row_scalar_positive_cache_hits, 1U);
	EXPECT_EQ(stats.row_scalar_search_hits, 1U);
	EXPECT_EQ(stats.row_scalar_search_misses, 1U);
	EXPECT_EQ(stats.row_bulk_lookup_calls, 1U);
	EXPECT_EQ(stats.row_bulk_lookup_keys, 5U);
	EXPECT_EQ(stats.row_bulk_cache_hits, 1U);
	EXPECT_EQ(stats.row_bulk_negative_cache_hits, 1U);
	EXPECT_EQ(stats.row_bulk_search_hits, 2U);
	EXPECT_EQ(stats.row_bulk_search_misses, 2U);
	EXPECT_TRUE(stats.row_scalar_index_opens_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_scalar_index_reads_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_index_opens_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_index_reads_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_searched_runs_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_search_hits_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_search_misses_by_size[0] > 0U);
	EXPECT_TRUE(stats.row_bulk_index_entries_advanced > 0U);
}

TEST_CASE(multiway_external_compaction_detail_records_input_lineage_and_phases)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto store_config = config(directory.path());
	store_config.profile_compaction_detail = true;
	MultiwayExternalRecordStore store(store_config, 4U);
	store.append_batch(1U, 111U, { { 10U, { 10U, 1U, 2U, 3U } }, { 12U, { 12U, 1U, 2U, 3U } } });
	store.append_batch(2U, 222U, { { 10U, { 10U, 2U, 2U, 3U } }, { 14U, { 14U, 2U, 2U, 3U } } });
	store.compact(true);
	store.append_batch(3U, 333U, { { 14U, { 14U, 3U, 2U, 3U } }, { 16U, { 16U, 3U, 2U, 3U } } });
	store.compact(true);

	const auto stats = store.stats();
	EXPECT_EQ(stats.compaction_detail_event_sequence, 2U);
	const auto& first = stats.compaction_detail_events[0U];
	const auto& second = stats.compaction_detail_events[1U];
	EXPECT_EQ(first.input_run_count, 2U);
	EXPECT_EQ(first.input_generation_count, 2U);
	EXPECT_EQ(first.input_generations[0U], 1U);
	EXPECT_EQ(first.input_generations[1U], 2U);
	EXPECT_EQ(first.input_record_count, 4U);
	EXPECT_EQ(first.output_record_count, 3U);
	EXPECT_EQ(first.accounted_read_bytes, 80U);
	EXPECT_EQ(second.input_generations[0U], first.output_generation);
	EXPECT_EQ(second.includes_previous_output, 1U);
	EXPECT_EQ(second.input_record_count, 5U);
	EXPECT_EQ(second.output_record_count, 4U);
	EXPECT_EQ(second.input_data_bytes, 60U);
	EXPECT_EQ(second.input_index_bytes, 40U);
	EXPECT_EQ(second.accounted_read_bytes, 100U);
	EXPECT_EQ(second.output_bytes, stats.compaction_written_bytes - first.output_bytes);
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup(14U, payload));
	EXPECT_EQ(payload[1U], 3U);
}

TEST_CASE(multiway_external_record_store_round_trips_and_recovers_batches)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	{
		MultiwayExternalRecordStore store(config(directory.path()), 4U);
		store.append_batch(1U, 0x1234U, records(10U));
		store.append_batch(3U, 0x5678U, records(20U));
		EXPECT_EQ(store.record_count(), 4U);
		EXPECT_EQ(store.generation(), 2U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(store.lookup(22U, payload));
		EXPECT_EQ(payload[0], 22U);
		EXPECT_TRUE(store.lookup(22U, payload));
		EXPECT_TRUE(!store.lookup(21U, payload));
		const auto stats = store.stats();
		EXPECT_TRUE(stats.cache_hits >= 1U);
		EXPECT_TRUE(stats.positive_cache_hits >= 1U);
		EXPECT_TRUE(stats.cache_misses >= 2U);
		EXPECT_TRUE(stats.disk_reads >= 2U);
		EXPECT_TRUE(stats.run_checks >= 2U);
	}
	{
		MultiwayExternalRecordStore reopened(config(directory.path()), 4U);
		EXPECT_EQ(reopened.record_count(), 4U);
		EXPECT_EQ(reopened.generation(), 2U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(reopened.lookup(10U, payload));
		EXPECT_EQ(payload[1], 0xa5U);
		EXPECT_TRUE(reopened.cache_capacity_records() > 0U);
		EXPECT_TRUE(reopened.cache_bytes() <= config(directory.path()).cache_bytes);
	}
}

TEST_CASE(multiway_external_profiled_record_lookup_preserves_newest_generation_and_cache)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 0x111U, { { 1U, { 1U, 10U } }, { 4U, { 4U, 10U } } });
	store.append_batch(2U, 0x222U, { { 3U, { 3U, 20U } }, { 4U, { 4U, 20U } } });
	MultiwayExternalRecordLookupProfile profile;
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup_profiled(4U, payload, profile));
	EXPECT_EQ(payload[1], 20U);
	EXPECT_EQ(profile.index_opens, 1U);
	EXPECT_EQ(profile.data_opens, 1U);
	EXPECT_TRUE(store.lookup_profiled(4U, payload, profile));
	EXPECT_EQ(profile.index_opens, 1U);
	EXPECT_TRUE(store.lookup_profiled(1U, payload, profile));
	EXPECT_EQ(payload[1], 10U);
	EXPECT_EQ(profile.index_opens, 2U);
	EXPECT_EQ(profile.data_opens, 2U);
	EXPECT_EQ(profile.run_range_skips, 1U);
	EXPECT_TRUE(!store.lookup_profiled(999U, payload, profile));
	EXPECT_EQ(profile.index_opens, 2U);
	EXPECT_EQ(profile.data_opens, 2U);
	EXPECT_EQ(profile.run_range_skips, 3U);
	EXPECT_TRUE(store.lookup(4U, payload));
	EXPECT_EQ(payload[1], 20U);
	store.append_batch(3U, 0x333U, { { 4U, { 4U, 30U } } });
	EXPECT_TRUE(store.lookup_profiled(4U, payload, profile));
	EXPECT_EQ(payload[1], 30U);
	EXPECT_EQ(profile.index_opens, 3U);
	EXPECT_EQ(profile.data_opens, 3U);
	EXPECT_EQ(profile.run_range_skips, 3U);
	MultiwayExternalRecordStore reopened(config(directory.path()), 2U);
	MultiwayExternalRecordLookupProfile reopened_profile;
	EXPECT_TRUE(reopened.lookup_profiled(1U, payload, reopened_profile));
	EXPECT_EQ(payload[1], 10U);
	EXPECT_EQ(reopened_profile.index_opens, 1U);
	EXPECT_EQ(reopened_profile.run_range_skips, 2U);
}

TEST_CASE(multiway_external_negative_lookup_cache_is_shared_and_invalidated_on_publish)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	store.append_batch(1U, 0x111U, {
		{ 10U, { 10U, 0xa5U, 0x5aU, 0xffU } },
		{ 14U, { 14U, 0xa5U, 0x5aU, 0xffU } },
	});
	MultiwayExternalRecordLookupProfile profile;
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(!store.lookup_profiled(11U, payload, profile));
	const auto disk_reads_after_profiled_miss = store.stats().disk_reads;
	const auto negative_cache_hits_before_lookup = store.stats().negative_cache_hits;
	const auto cache_hits_before_lookup = store.stats().cache_hits;
	EXPECT_TRUE(!store.lookup(11U, payload));
	EXPECT_EQ(store.stats().disk_reads, disk_reads_after_profiled_miss);
	EXPECT_EQ(store.stats().cache_hits, cache_hits_before_lookup + 1U);
	EXPECT_EQ(store.stats().negative_cache_hits, negative_cache_hits_before_lookup + 1U);

	OrderedRecordCapture cached_matching;
	const auto cache_hits_before_matching = store.stats().cache_hits;
	EXPECT_TRUE(store.visit_matching_records({ 11U }, capture_ordered_record, &cached_matching));
	EXPECT_TRUE(cached_matching.keys.empty());
	EXPECT_EQ(store.stats().cache_hits, cache_hits_before_matching + 1U);

	OrderedRecordCapture matching;
	EXPECT_TRUE(store.visit_matching_records({ 12U }, capture_ordered_record, &matching));
	EXPECT_TRUE(matching.keys.empty());
	const auto disk_reads_after_matching_miss = store.stats().disk_reads;
	const auto cache_hits_before_profiled_lookup = store.stats().cache_hits;
	EXPECT_TRUE(!store.lookup_profiled(12U, payload, profile));
	EXPECT_EQ(store.stats().disk_reads, disk_reads_after_matching_miss);
	EXPECT_EQ(store.stats().cache_hits, cache_hits_before_profiled_lookup + 1U);

	store.append_batch(2U, 0x222U, { { 11U, { 11U, 0xa5U, 0x5aU, 0xffU } } });
	EXPECT_TRUE(store.lookup(11U, payload));
	EXPECT_EQ(payload[0], 11U);
}

TEST_CASE(multiway_external_negative_lookup_cache_handles_slot_collisions)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto settings = config(directory.path());
	settings.cache_bytes = 64U;
	MultiwayExternalRecordStore store(settings, 4U);
	EXPECT_EQ(store.cache_capacity_records(), 1U);
	store.append_batch(1U, 0x111U, records(10U));
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(!store.lookup(11U, payload));
	EXPECT_TRUE(store.lookup(10U, payload));
	const auto disk_reads_after_collision = store.stats().disk_reads;
	EXPECT_TRUE(!store.lookup(11U, payload));
	EXPECT_TRUE(store.stats().disk_reads > disk_reads_after_collision);
	const auto disk_reads_after_negative_hit = store.stats().disk_reads;
	MultiwayExternalRecordLookupProfile profile;
	EXPECT_TRUE(!store.lookup_profiled(11U, payload, profile));
	EXPECT_EQ(store.stats().disk_reads, disk_reads_after_negative_hit);
}

TEST_CASE(multiway_external_negative_lookup_cache_can_be_disabled_without_changing_results)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto settings = config(directory.path());
	settings.cache_negative_lookups = false;
	MultiwayExternalRecordStore store(settings, 4U);
	store.append_batch(1U, 0x111U, {
		{ 10U, { 10U, 0xa5U, 0x5aU, 0xffU } },
		{ 14U, { 14U, 0xa5U, 0x5aU, 0xffU } },
	});
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(!store.lookup(11U, payload));
	const auto reads_after_first_miss = store.stats().disk_reads;
	EXPECT_TRUE(!store.lookup(11U, payload));
	EXPECT_TRUE(store.stats().disk_reads > reads_after_first_miss);
	EXPECT_EQ(store.stats().negative_cache_hits, 0U);

	MultiwayExternalRecordLookupProfile profile;
	EXPECT_TRUE(!store.lookup_profiled(12U, payload, profile));
	const auto cache_misses_after_profiled_lookup = store.stats().cache_misses;
	OrderedRecordCapture matching;
	EXPECT_TRUE(store.visit_matching_records({ 12U }, capture_ordered_record, &matching));
	EXPECT_TRUE(matching.keys.empty());
	EXPECT_EQ(store.stats().cache_misses, cache_misses_after_profiled_lookup + 1U);
	EXPECT_EQ(store.stats().negative_cache_hits, 0U);

	store.append_batch(2U, 0x222U, { { 11U, { 11U, 0xa5U, 0x5aU, 0xffU } } });
	EXPECT_TRUE(store.lookup(11U, payload));
	EXPECT_EQ(payload[0], 11U);
}

TEST_CASE(multiway_external_profiled_record_lookup_rejects_truncated_newest_run)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 0x111U, { { 4U, { 4U, 10U } } });
	store.append_batch(2U, 0x222U, { { 4U, { 4U, 20U } } });
	std::filesystem::resize_file(directory.path() / "run_2.dat", 0U);
	MultiwayExternalRecordLookupProfile profile;
	std::vector<std::uint8_t> payload;
	EXPECT_THROW(store.lookup_profiled(4U, payload, profile), std::runtime_error);
	EXPECT_EQ(profile.index_opens, 1U);
	EXPECT_EQ(profile.data_reads, 1U);
}

TEST_CASE(multiway_external_profiled_record_lookup_rejects_truncated_newest_index)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 0x111U, { { 4U, { 4U, 10U } } });
	store.append_batch(2U, 0x222U, { { 4U, { 4U, 20U } } });
	std::filesystem::resize_file(directory.path() / "run_2.idx", 0U);
	MultiwayExternalRecordLookupProfile profile;
	std::vector<std::uint8_t> payload;
	EXPECT_THROW(store.lookup_profiled(4U, payload, profile), std::runtime_error);
	EXPECT_EQ(profile.index_opens, 1U);
	EXPECT_EQ(profile.index_reads, 1U);
	EXPECT_EQ(profile.data_opens, 0U);
}

TEST_CASE(multiway_external_storage_reports_cache_compaction_and_disk_metrics)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	store.append_batch(1U, 0x111U, records(10U));
	store.append_batch(2U, 0x222U, records(20U));
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup(10U, payload));
	EXPECT_TRUE(store.lookup(10U, payload));
	const auto cache_stats = store.stats();
	EXPECT_TRUE(cache_stats.cache_hits > 0U);
	EXPECT_TRUE(cache_stats.cache_misses > 0U);
	store.compact();
	const auto compacted_stats = store.stats();
	EXPECT_EQ(compacted_stats.compaction_read_bytes, 80U);
	EXPECT_EQ(compacted_stats.compaction_written_bytes, 80U);
	EXPECT_EQ(compacted_stats.compaction_detail_event_sequence, 0U);
	EXPECT_EQ(compacted_stats.row_bulk_lookup_calls, 0U);
	const auto usage = store.disk_usage();
	EXPECT_EQ(usage.live_segment_bytes, 80U);
	EXPECT_EQ(usage.retained_segment_bytes, 0U);
}

TEST_CASE(multiway_external_record_store_visits_latest_records_in_bounded_key_order)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 0x111U, { { 1U, { 1U, 10U } }, { 4U, { 4U, 10U } }, { 7U, { 7U, 10U } }, { 10U, { 10U, 10U } } });
	store.append_batch(2U, 0x222U, { { 3U, { 3U, 20U } }, { 4U, { 4U, 20U } }, { 8U, { 8U, 20U } }, { 10U, { 10U, 20U } } });

	OrderedRecordCapture before_compaction;
	EXPECT_TRUE(store.visit_ordered_records(capture_ordered_record, &before_compaction));
	EXPECT_EQ(before_compaction.keys,
		(std::vector<std::uint64_t>{ 1U, 3U, 4U, 7U, 8U, 10U }));
	EXPECT_EQ(before_compaction.payloads[2][1], 20U);
	std::vector<std::uint8_t> cached_latest;
	EXPECT_TRUE(store.lookup(4U, cached_latest));
	OrderedRecordCapture matching;
	EXPECT_TRUE(store.visit_matching_records({ 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U },
		capture_ordered_record, &matching));
	EXPECT_EQ(matching.keys, before_compaction.keys);
	EXPECT_EQ(matching.payloads, before_compaction.payloads);
	EXPECT_THROW(store.visit_matching_records({ 4U, 3U }, capture_ordered_record, &matching),
		std::invalid_argument);
	OrderedRecordCapture matching_stopped;
	matching_stopped.stop_after = 1U;
	EXPECT_EQ(store.visit_matching_records({ 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U },
				  capture_ordered_record, &matching_stopped),
		false);
	EXPECT_EQ(matching_stopped.keys, (std::vector<std::uint64_t>{ 1U }));

	OrderedRecordCapture stopped;
	stopped.stop_after = 1U;
	EXPECT_EQ(store.visit_ordered_records(capture_ordered_record, &stopped), false);
	EXPECT_EQ(stopped.keys.size(), 1U);

	store.compact();
	OrderedRecordCapture after_compaction;
	EXPECT_TRUE(store.visit_ordered_records(capture_ordered_record, &after_compaction));
	EXPECT_EQ(after_compaction.keys, before_compaction.keys);
	EXPECT_EQ(after_compaction.payloads, before_compaction.payloads);
	store.append_batch(3U, 0x333U, { { 5U, { 5U, 30U } } });
	store.append_batch(4U, 0x444U, { { 6U, { 6U, 40U } } });
	EXPECT_THROW(store.visit_ordered_records(capture_ordered_record, &after_compaction),
		std::runtime_error);
}

TEST_CASE(multiway_external_record_store_seeks_across_large_matching_data_gaps)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto settings = config(directory.path());
	settings.maximum_wal_bytes = 65536U;
	settings.segment_target_bytes = 65536U;
	settings.compaction_scratch_bytes = 131072U;
	MultiwayExternalRecordStore store(settings, 4U);
	std::vector<MultiwayExternalRecord> source;
	source.reserve(5000U);
	for (std::uint64_t key = 1U; key <= 5000U; ++key)
		source.push_back({ key, { static_cast<std::uint8_t>(key), 0xa5U, 0x5aU, 0xffU } });
	store.append_batch(1U, 0x111U, source);

	OrderedRecordCapture matching;
	MultiwayExternalRecordLookupProfile profile;
	EXPECT_TRUE(store.visit_matching_records({ 1U, 5000U }, capture_ordered_record, &matching,
		&profile));
	EXPECT_EQ(matching.keys, (std::vector<std::uint64_t>{ 1U, 5000U }));
	EXPECT_EQ(matching.payloads[0], source.front().payload);
	EXPECT_EQ(matching.payloads[1], source.back().payload);
	EXPECT_EQ(profile.index_opens, 1U);
	EXPECT_EQ(profile.index_reads, 2U);
}

TEST_CASE(multiway_external_record_store_uses_bounded_constant_time_cache_slots)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto settings = config(directory.path());
	settings.cache_bytes = 64U;
	MultiwayExternalRecordStore store(settings, 4U);
	EXPECT_EQ(store.cache_capacity_records(), 1U);
	store.append_batch(1U, 0x55U, records(10U));
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup(10U, payload));
	std::array<std::uint8_t, 4U> fixed_payload{};
	EXPECT_TRUE(store.lookup(10U, fixed_payload.data(), fixed_payload.size()));
	EXPECT_EQ(fixed_payload[0], payload[0]);
	EXPECT_TRUE(store.lookup(12U, payload));
	EXPECT_TRUE(store.lookup(12U, payload));
	const auto stats = store.stats();
	EXPECT_EQ(stats.cache_misses, 2U);
	EXPECT_EQ(stats.cache_hits, 2U);
	EXPECT_EQ(stats.cache_evictions, 1U);
}

TEST_CASE(multiway_external_generation_manifest_is_atomic_and_checksummed)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 7U;
	first.merge_fingerprint = 0x1234U;
	first.catalog_generation = 2U;
	first.public_state_count = 100U;
	first.row_generation = 3U;
	first.row_count = 40U;
	first.page_generation = 4U;
	first.page_count = 75U;
	first.logical_value_count = 123U;
	first.content_hash = 0x9876U;
	publish_multiway_external_generation(directory.path(), first, false);
	MultiwayExternalGenerationManifest loaded{};
	EXPECT_TRUE(load_multiway_external_generation(directory.path(), loaded));
	EXPECT_EQ(loaded.generation, first.generation);
	EXPECT_EQ(loaded.committed_batch_number, first.committed_batch_number);
	EXPECT_EQ(loaded.public_state_count, first.public_state_count);
	EXPECT_EQ(loaded.page_count, first.page_count);
	EXPECT_EQ(loaded.logical_value_count, first.logical_value_count);
	EXPECT_EQ(loaded.content_hash, first.content_hash);

	auto second = first;
	second.generation = 2U;
	second.committed_batch_number = 8U;
	std::ofstream(directory.path() / "TRAINING_CURRENT.tmp", std::ios::binary).put('x');
	bool publication_rejected = false;
	try
	{
		publish_multiway_external_generation(directory.path(), second, false);
	}
	catch (const std::runtime_error&)
	{
		publication_rejected = true;
	}
	EXPECT_TRUE(publication_rejected);
	EXPECT_TRUE(load_multiway_external_generation(directory.path(), loaded));
	EXPECT_EQ(loaded.generation, first.generation);

	std::error_code ignored;
	std::filesystem::remove(directory.path() / "TRAINING_CURRENT.tmp", ignored);
	{
		std::fstream current(directory.path() / "TRAINING_CURRENT", std::ios::binary | std::ios::in | std::ios::out);
		char byte = 0;
		current.read(&byte, 1);
		byte ^= 1;
		current.seekp(0);
		current.write(&byte, 1);
	}
	bool corruption_rejected = false;
	try
	{
		load_multiway_external_generation(directory.path(), loaded);
	}
	catch (const std::invalid_argument&)
	{
		corruption_rejected = true;
	}
	EXPECT_TRUE(corruption_rejected);
}

TEST_CASE(multiway_external_generation_manifest_loads_schema_one_fail_closed)
{
	using namespace texas::solver::multiway;
	const auto legacy_bytes = [](std::uint64_t row_count) {
		std::vector<std::uint8_t> bytes{ 'T', 'X', 'M', 'W', 'G', 'E', 'N', '1' };
		const auto append_u32 = [&bytes](std::uint32_t value) {
			for (unsigned shift = 0U; shift < 32U; shift += 8U)
				bytes.push_back(static_cast<std::uint8_t>(value >> shift));
		};
		const auto append_u64 = [&bytes](std::uint64_t value) {
			for (unsigned shift = 0U; shift < 64U; shift += 8U)
				bytes.push_back(static_cast<std::uint8_t>(value >> shift));
		};
		append_u32(1U);
		append_u32(0U);
		for (const auto field : std::array<std::uint64_t, 10U>{
				 1U, 1U, 7U, 0U, 0U, 0U, row_count, 0U, 0U, 9U })
			append_u64(field);
		auto checksum = texas::core::fingerprint::FNV1A_OFFSET;
		for (const auto byte : bytes)
			texas::core::fingerprint::append_u8(checksum, byte);
		append_u64(texas::core::fingerprint::finish(checksum));
		return bytes;
	};
	const auto write_legacy = [&legacy_bytes](const std::filesystem::path& directory,
								  std::uint64_t row_count) {
		std::filesystem::create_directories(directory);
		const auto bytes = legacy_bytes(row_count);
		std::ofstream output(directory / "TRAINING_CURRENT", std::ios::binary);
		output.write(reinterpret_cast<const char*>(bytes.data()),
			static_cast<std::streamsize>(bytes.size()));
	};
	TestDirectory empty_rows_directory;
	write_legacy(empty_rows_directory.path(), 0U);
	MultiwayExternalGenerationManifest loaded{};
	EXPECT_TRUE(load_multiway_external_generation(empty_rows_directory.path(), loaded));
	EXPECT_EQ(loaded.logical_value_count, 0U);
	TestDirectory existing_rows_directory;
	write_legacy(existing_rows_directory.path(), 1U);
	EXPECT_TRUE(load_multiway_external_generation(existing_rows_directory.path(), loaded));
	EXPECT_EQ(loaded.logical_value_count, std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE(multiway_external_checkpoint_manifest_round_trips_and_rejects_identity_drift)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto path = directory.path() / "checkpoint.manifest";
	const auto storage_directory = directory.path() / "storage";
	std::filesystem::create_directory(storage_directory);
	MultiwayExternalCheckpointManifest checkpoint{};
	checkpoint.model_identity_hash = 11U;
	checkpoint.workflow_identity_hash = 12U;
	checkpoint.storage_identity_hash = 13U;
	checkpoint.schedule_hash = 14U;
	checkpoint.completed_batches = 5U;
	checkpoint.completed_trajectories = 500U;
	checkpoint.pruned_negative_regrets = 3U;
	checkpoint.late_window_start_batch = 4U;
	checkpoint.terminal_visits = 501U;
	checkpoint.leaf_visits = 502U;
	checkpoint.missing_lookup_requests = 2U;
	checkpoint.preflop_rows = 1U;
	checkpoint.flop_rows = 2U;
	checkpoint.turn_rows = 3U;
	checkpoint.river_rows = 4U;
	checkpoint.street_visits = { 10U, 20U, 30U, 40U };
	checkpoint.linear_iteration_weighting = 1U;
	checkpoint.discounting_enabled = 1U;
	checkpoint.negative_regret_pruning_enabled = 0U;
	checkpoint.late_window_baseline = { 0.25, 0.75 };
	checkpoint.generation = { 7U, 6U, 15U, 4U, 3U, 5U, 2U, 8U, 9U, 10U, 16U };
	checkpoint.wal_generation = 6U;
	write_empty_component_manifests(storage_directory, checkpoint.generation);
	publish_multiway_external_generation(storage_directory, checkpoint.generation, false);
	save_multiway_external_checkpoint_manifest(path, storage_directory, checkpoint, false);
	const auto loaded = load_multiway_external_checkpoint_manifest(path, storage_directory,
		11U, 12U, 13U, 14U);
	EXPECT_EQ(loaded.backend_schema, MULTIWAY_EXTERNAL_NODE_RECORD_SCHEMA);
	EXPECT_EQ(loaded.completed_batches, 5U);
	EXPECT_EQ(loaded.completed_trajectories, 500U);
	EXPECT_EQ(loaded.pruned_negative_regrets, 3U);
	EXPECT_EQ(loaded.late_window_start_batch, 4U);
	EXPECT_EQ(loaded.terminal_visits, 501U);
	EXPECT_EQ(loaded.leaf_visits, 502U);
	EXPECT_EQ(loaded.missing_lookup_requests, 2U);
	EXPECT_EQ(loaded.preflop_rows, 1U);
	EXPECT_EQ(loaded.flop_rows, 2U);
	EXPECT_EQ(loaded.turn_rows, 3U);
	EXPECT_EQ(loaded.river_rows, 4U);
	EXPECT_EQ(loaded.street_visits[0], 10U);
	EXPECT_EQ(loaded.street_visits[3], 40U);
	EXPECT_EQ(loaded.linear_iteration_weighting, 1U);
	EXPECT_EQ(loaded.discounting_enabled, 1U);
	EXPECT_EQ(loaded.negative_regret_pruning_enabled, 0U);
	EXPECT_EQ(loaded.late_window_baseline.size(), 2U);
	EXPECT_NEAR(loaded.late_window_baseline[0], 0.25, 0.0);
	EXPECT_NEAR(loaded.late_window_baseline[1], 0.75, 0.0);
	EXPECT_EQ(loaded.generation.content_hash, 16U);
	auto inconsistent_progress = checkpoint;
	inconsistent_progress.completed_batches = checkpoint.generation.committed_batch_number;
	EXPECT_THROW(save_multiway_external_checkpoint_manifest(
					 directory.path() / "invalid.manifest", storage_directory, inconsistent_progress, false),
		std::invalid_argument);
	bool model_mismatch_rejected = false;
	try
	{
		static_cast<void>(load_multiway_external_checkpoint_manifest(path, storage_directory,
			99U, 12U, 13U, 14U));
	}
	catch (const std::invalid_argument&)
	{
		model_mismatch_rejected = true;
	}
	EXPECT_TRUE(model_mismatch_rejected);
	auto newer_generation = checkpoint.generation;
	++newer_generation.generation;
	auto committed_newer_generation = newer_generation;
	committed_newer_generation.committed_batch_number = 7U;
	committed_newer_generation.merge_fingerprint = 17U;
	write_empty_component_manifests(storage_directory, committed_newer_generation);
	publish_multiway_external_generation(storage_directory, committed_newer_generation, false);
	const auto older = load_multiway_external_checkpoint_manifest(path, storage_directory,
		11U, 12U, 13U, 14U);
	EXPECT_EQ(older.generation.generation, 7U);
	write_empty_component_manifests(storage_directory, checkpoint.generation);
	publish_multiway_external_generation(storage_directory, checkpoint.generation, false);
	{
		std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
		file.seekg(-1, std::ios::end);
		char checksum_byte = 0;
		file.read(&checksum_byte, 1);
		checksum_byte ^= 0x01;
		file.seekp(-1, std::ios::end);
		file.write(&checksum_byte, 1);
	}
	bool checksum_mismatch_rejected = false;
	try
	{
		static_cast<void>(load_multiway_external_checkpoint_manifest(path, storage_directory,
			11U, 12U, 13U, 14U));
	}
	catch (const std::invalid_argument&)
	{
		checksum_mismatch_rejected = true;
	}
	EXPECT_TRUE(checksum_mismatch_rejected);
}

TEST_CASE(multiway_external_checkpoint_capture_uses_published_generation_without_payload_export)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalGenerationManifest generation{};
	generation.generation = 9U;
	generation.committed_batch_number = 6U;
	generation.merge_fingerprint = 41U;
	generation.catalog_generation = 7U;
	generation.public_state_count = 12U;
	generation.row_generation = 8U;
	generation.row_count = 3U;
	generation.page_generation = 9U;
	generation.page_count = 4U;
	generation.logical_value_count = 16U;
	generation.content_hash = 55U;
	write_empty_component_manifests(directory.path(), generation);
	publish_multiway_external_generation(directory.path(), generation, false);

	const auto checkpoint = make_multiway_external_checkpoint_manifest(
		directory.path(), 11U, 12U, 13U, 14U, 500U);
	EXPECT_EQ(checkpoint.model_identity_hash, 11U);
	EXPECT_EQ(checkpoint.workflow_identity_hash, 12U);
	EXPECT_EQ(checkpoint.storage_identity_hash, 13U);
	EXPECT_EQ(checkpoint.schedule_hash, 14U);
	EXPECT_EQ(checkpoint.completed_trajectories, 500U);
	EXPECT_EQ(checkpoint.wal_generation, generation.committed_batch_number);
	EXPECT_EQ(checkpoint.generation.content_hash, generation.content_hash);
	EXPECT_TRUE(checkpoint.segments[0].empty());

	EXPECT_THROW(make_multiway_external_checkpoint_manifest(
					 directory.path(), 0U, 12U, 13U, 14U, 500U),
		std::invalid_argument);
}

TEST_CASE(multiway_external_checkpoint_manifest_loads_legacy_schema6_without_training_extension)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto path = directory.path() / "checkpoint.manifest";
	MultiwayExternalCheckpointManifest checkpoint{};
	checkpoint.model_identity_hash = 11U;
	checkpoint.workflow_identity_hash = 12U;
	checkpoint.storage_identity_hash = 13U;
	checkpoint.schedule_hash = 14U;
	checkpoint.completed_trajectories = 20U;
	checkpoint.generation = { 3U, 2U, 15U, 2U, 2U, 2U, 1U, 2U, 2U, 4U, 16U };
	checkpoint.wal_generation = 2U;
	write_empty_component_manifests(directory.path(), checkpoint.generation);
	publish_multiway_external_generation(directory.path(), checkpoint.generation, false);
	save_multiway_external_checkpoint_manifest(path, directory.path(), checkpoint, false);

	std::ifstream input(path, std::ios::binary);
	std::vector<std::uint8_t> legacy((std::istreambuf_iterator<char>(input)),
		std::istreambuf_iterator<char>());
	constexpr std::size_t kTrainingExtensionBytes = 132U;
	EXPECT_TRUE(legacy.size() > kTrainingExtensionBytes + 8U);
	legacy.resize(legacy.size() - kTrainingExtensionBytes - 8U);
	auto checksum = texas::core::fingerprint::FNV1A_OFFSET;
	for (const auto byte : legacy)
		texas::core::fingerprint::append_u8(checksum, byte);
	append_u64(legacy, texas::core::fingerprint::finish(checksum));
	std::ofstream output(path, std::ios::binary | std::ios::trunc);
	output.write(reinterpret_cast<const char*>(legacy.data()),
		static_cast<std::streamsize>(legacy.size()));
	EXPECT_TRUE(static_cast<bool>(output));
	output.close();

	const auto loaded = load_multiway_external_checkpoint_manifest(path, directory.path(),
		11U, 12U, 13U, 14U);
	EXPECT_EQ(loaded.completed_trajectories, 20U);
	EXPECT_EQ(loaded.completed_batches, 0U);
	EXPECT_TRUE(loaded.late_window_baseline.empty());
}

TEST_CASE(multiway_external_checkpoint_manifest_publication_failure_preserves_prior_file)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto path = directory.path() / "checkpoint.manifest";
	const auto storage_directory = directory.path() / "storage";
	std::filesystem::create_directory(storage_directory);
	MultiwayExternalCheckpointManifest checkpoint{};
	checkpoint.model_identity_hash = 11U;
	checkpoint.workflow_identity_hash = 12U;
	checkpoint.storage_identity_hash = 13U;
	checkpoint.schedule_hash = 14U;
	checkpoint.generation = { 7U, 6U, 15U, 4U, 3U, 5U, 2U, 8U, 9U, 10U, 16U };
	checkpoint.wal_generation = 6U;
	write_empty_component_manifests(storage_directory, checkpoint.generation);
	publish_multiway_external_generation(storage_directory, checkpoint.generation, false);
	save_multiway_external_checkpoint_manifest(path, storage_directory, checkpoint, false);
	auto next = checkpoint;
	next.completed_trajectories = 600U;
	bool publication_failed = false;
	try
	{
		save_multiway_external_checkpoint_manifest(path, storage_directory, next, false, { true });
	}
	catch (const std::runtime_error&)
	{
		publication_failed = true;
	}
	EXPECT_TRUE(publication_failed);
	EXPECT_TRUE(!std::filesystem::exists(path.string() + ".tmp"));
	EXPECT_THROW(save_multiway_external_checkpoint_manifest(
					 path, storage_directory, next, false, {}, std::numeric_limits<std::uint64_t>::max()),
		std::length_error);
	const auto loaded = load_multiway_external_checkpoint_manifest(path, storage_directory,
		11U, 12U, 13U, 14U);
	EXPECT_EQ(loaded.generation.generation, 7U);
}

TEST_CASE(multiway_external_checkpoint_parallel_segment_validation_rejects_corruption)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	constexpr std::uint64_t kBatchCount = 12U;
	const std::array<std::filesystem::path, 3U> component_paths = {
		directory.path() / "catalog", directory.path() / "rows", directory.path() / "pages"
	};
	std::array<std::uint64_t, 3U> component_generations{};
	for (std::size_t component = 0U; component < component_paths.size(); ++component)
	{
		MultiwayExternalRecordStore store(config(component_paths[component]), 4U);
		for (std::uint64_t batch = 1U; batch <= kBatchCount; ++batch)
			store.append_batch(batch, batch, records(batch * 10U));
		component_generations[component] = store.generation();
	}
	MultiwayExternalGenerationManifest generation{};
	generation.generation = 1U;
	generation.committed_batch_number = kBatchCount;
	generation.merge_fingerprint = 99U;
	generation.catalog_generation = component_generations[0];
	generation.public_state_count = kBatchCount;
	generation.row_generation = component_generations[1];
	generation.row_count = kBatchCount;
	generation.page_generation = component_generations[2];
	generation.page_count = kBatchCount;
	generation.logical_value_count = kBatchCount;
	generation.content_hash = 100U;
	publish_multiway_external_generation(directory.path(), generation, false);
	const auto checkpoint_path = directory.path() / "checkpoint.manifest";
	auto checkpoint = make_multiway_external_checkpoint_manifest(
		directory.path(), 11U, 12U, 13U, 14U, 1000U);
	EXPECT_TRUE(checkpoint.segments[2].size() >= 4U);
	save_multiway_external_checkpoint_manifest(checkpoint_path, directory.path(), checkpoint, false);
	const auto loaded = load_multiway_external_checkpoint_manifest(
		checkpoint_path, directory.path(), 11U, 12U, 13U, 14U);
	EXPECT_EQ(loaded.segments[2].size(), checkpoint.segments[2].size());

	const auto corrupted_segment = component_paths[2] / ("run_" + std::to_string(checkpoint.segments[2].back().generation) + ".dat");
	std::fstream file(corrupted_segment, std::ios::binary | std::ios::in | std::ios::out);
	char byte = 0;
	file.read(&byte, 1);
	EXPECT_TRUE(static_cast<bool>(file));
	byte ^= 0x01;
	file.seekp(0);
	file.write(&byte, 1);
	EXPECT_TRUE(static_cast<bool>(file));
	file.close();
	EXPECT_THROW(load_multiway_external_checkpoint_manifest(
					 checkpoint_path, directory.path(), 11U, 12U, 13U, 14U),
		std::invalid_argument);
}

TEST_CASE(multiway_external_reopen_removes_only_unreferenced_and_temporary_runs)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	{
		MultiwayExternalRecordStore store(config(directory.path()), 4U);
		store.append_batch(1U, 1U, records(1U));
		store.append_batch(2U, 2U, records(10U));
		store.append_batch(3U, 3U, records(20U));
		store.compact();
	}
	for (const auto* name : { "run_2.dat", "run_2.idx", "run_01.dat", "run_4.dat.tmp",
			 "run_99.idx", "CURRENT.tmp" })
	{
		std::ofstream output(directory.path() / name, std::ios::binary);
		output.put('x');
		EXPECT_TRUE(static_cast<bool>(output));
	}
	{
		MultiwayExternalRecordStore reopened(config(directory.path()), 4U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(reopened.lookup(1U, payload));
		EXPECT_EQ(payload[0], 1U);
		EXPECT_TRUE(reopened.lookup(20U, payload));
		EXPECT_EQ(payload[0], 20U);
		for (const auto* name : { "run_1.dat", "run_1.idx", "run_4.dat", "run_4.idx" })
			EXPECT_TRUE(std::filesystem::exists(directory.path() / name));
		for (const auto* name : { "run_2.dat", "run_2.idx", "run_01.dat", "run_4.dat.tmp",
				 "run_99.idx", "CURRENT.tmp" })
			EXPECT_TRUE(!std::filesystem::exists(directory.path() / name));
	}
}

TEST_CASE(multiway_external_checkpoint_pins_runs_during_compaction)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const std::array<std::filesystem::path, 3U> component_paths = {
		directory.path() / "catalog", directory.path() / "rows", directory.path() / "pages"
	};
	for (const auto& component_path : component_paths)
	{
		MultiwayExternalRecordStore store(config(component_path), 4U);
		store.append_batch(1U, 1U, records(1U));
		store.append_batch(2U, 2U, records(8U));
	}
	MultiwayExternalGenerationManifest generation{};
	generation.generation = 1U;
	generation.committed_batch_number = 2U;
	generation.merge_fingerprint = 2U;
	generation.catalog_generation = generation.row_generation = generation.page_generation = 2U;
	generation.content_hash = 3U;
	publish_multiway_external_generation(directory.path(), generation, false);
	MultiwayExternalCheckpointManifest checkpoint{};
	checkpoint.model_identity_hash = 11U;
	checkpoint.workflow_identity_hash = 12U;
	checkpoint.storage_identity_hash = 13U;
	checkpoint.schedule_hash = 14U;
	checkpoint.generation = generation;
	checkpoint.wal_generation = generation.committed_batch_number;
	const auto checkpoint_path = directory.path() / "checkpoint.manifest";
	save_multiway_external_checkpoint_manifest(checkpoint_path, directory.path(), checkpoint, false);
	{
		MultiwayExternalRecordStore store(config(component_paths[0]), 4U);
		store.append_batch(3U, 3U, records(20U));
		store.compact();
		EXPECT_EQ(store.generation(), 4U);
		EXPECT_TRUE(std::filesystem::exists(component_paths[0] / "run_2.dat"));
	}
	for (const auto* name : { "run_0002.dat", "run_2.dat.tmp" })
	{
		std::ofstream output(component_paths[0] / name, std::ios::binary);
		output.put('x');
		EXPECT_TRUE(static_cast<bool>(output));
	}
	MultiwayExternalRecordStore reopened(config(component_paths[0]), 4U);
	EXPECT_TRUE(std::filesystem::exists(component_paths[0] / "run_1.dat"));
	EXPECT_TRUE(std::filesystem::exists(component_paths[0] / "run_2.dat"));
	EXPECT_TRUE(std::filesystem::exists(component_paths[0] / "run_0002.dat"));
	EXPECT_TRUE(!std::filesystem::exists(component_paths[0] / "run_2.dat.tmp"));
	const auto usage = reopened.disk_usage();
	EXPECT_TRUE(usage.live_segment_bytes > 0U);
	EXPECT_EQ(usage.retained_segment_bytes,
		std::filesystem::file_size(component_paths[0] / "run_2.dat") + std::filesystem::file_size(component_paths[0] / "run_2.idx"));
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(reopened.lookup(10U, payload));
	EXPECT_EQ(payload[0], 10U);
	const auto restored_checkpoint = load_multiway_external_checkpoint_manifest(
		checkpoint_path, directory.path(), 11U, 12U, 13U, 14U);
	EXPECT_EQ(restored_checkpoint.generation.generation, 1U);
	MultiwayExternalGenerationManifest advanced{};
	advanced.generation = 2U;
	advanced.committed_batch_number = 3U;
	advanced.merge_fingerprint = 3U;
	advanced.catalog_generation = 4U;
	advanced.row_generation = advanced.page_generation = 2U;
	advanced.content_hash = 4U;
	publish_multiway_external_generation(directory.path(), advanced, false);
	bool partial_restore_failed = false;
	try
	{
		static_cast<void>(restore_multiway_external_checkpoint(
			checkpoint_path, directory.path(), 11U, 12U, 13U, 14U, false, { 1U, false }));
	}
	catch (const std::runtime_error&)
	{
		partial_restore_failed = true;
	}
	EXPECT_TRUE(partial_restore_failed);
	MultiwayExternalGenerationManifest after_failed_restore{};
	EXPECT_TRUE(load_multiway_external_generation(directory.path(), after_failed_restore));
	EXPECT_EQ(after_failed_restore.generation, 2U);
	bool interrupted_restore = false;
	try
	{
		static_cast<void>(restore_multiway_external_checkpoint(
			checkpoint_path, directory.path(), 11U, 12U, 13U, 14U, false, { 1U, false, true }));
	}
	catch (const std::runtime_error&)
	{
		interrupted_restore = true;
	}
	EXPECT_TRUE(interrupted_restore);
	MultiwayExternalBatchTransaction recovered_restore(directory.path(), false);
	EXPECT_EQ(recovered_restore.current_manifest().generation, 2U);
	const auto restored = restore_multiway_external_checkpoint(
		checkpoint_path, directory.path(), 11U, 12U, 13U, 14U, false);
	EXPECT_EQ(restored.generation.generation, 1U);
	MultiwayExternalGenerationManifest live{};
	EXPECT_TRUE(load_multiway_external_generation(directory.path(), live));
	EXPECT_EQ(live.generation, 1U);
	{
		MultiwayExternalRecordStore old_generation(config(component_paths[0]), 4U);
		EXPECT_EQ(old_generation.generation(), 2U);
		EXPECT_EQ(old_generation.record_count(), 4U);
	}
	std::filesystem::remove(checkpoint_path);
	release_multiway_external_checkpoint_manifest_pins(checkpoint_path, directory.path(), 13U, false);
	{
		MultiwayExternalRecordStore old_generation(config(component_paths[0]), 4U);
		old_generation.append_batch(3U, 3U, records(20U));
		old_generation.compact();
	}
	MultiwayExternalRecordStore after_release(config(component_paths[0]), 4U);
	EXPECT_TRUE(!std::filesystem::exists(component_paths[0] / "run_2.dat"));
	EXPECT_EQ(after_release.record_count(), 6U);
}

TEST_CASE(multiway_external_batch_transaction_rolls_back_partial_component_publication)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_path = directory.path() / "catalog";
	const auto rows_path = directory.path() / "rows";
	const auto pages_path = directory.path() / "pages";
	const std::vector<MultiwayExternalRecord> initial = { { 1U, { 1U, 2U, 3U, 4U } } };
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 0x111U, initial);
	}
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 1U;
	first.merge_fingerprint = 0x111U;
	first.catalog_generation = first.row_generation = first.page_generation = 1U;
	first.public_state_count = first.row_count = first.page_count = 1U;
	first.logical_value_count = 1U;
	publish_multiway_external_generation(directory.path(), first, false);
	{
		MultiwayExternalBatchTransaction transaction(directory.path(), false);
		transaction.begin_batch(2U, 0x222U);
		for (const auto& path : { catalog_path, rows_path })
		{
			MultiwayExternalRecordStore store(config(path), 4U);
			store.append_batch(2U, 0x222U, { { 2U, { 5U, 6U, 7U, 8U } } });
		}
	}
	MultiwayExternalBatchTransaction recovered(directory.path(), false);
	EXPECT_EQ(recovered.current_manifest().committed_batch_number, 1U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(store.lookup(1U, payload));
		EXPECT_TRUE(!store.lookup(2U, payload));
		EXPECT_EQ(store.generation(), 1U);
	}
}

TEST_CASE(multiway_external_batch_transaction_publishes_one_verified_commit_point)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_path = directory.path() / "catalog";
	const auto rows_path = directory.path() / "rows";
	const auto pages_path = directory.path() / "pages";
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 0x111U, { { 1U, { 1U, 2U, 3U, 4U } } });
	}
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 1U;
	first.merge_fingerprint = 0x111U;
	first.catalog_generation = first.row_generation = first.page_generation = 1U;
	publish_multiway_external_generation(directory.path(), first, false);
	MultiwayExternalBatchTransaction transaction(directory.path(), false);
	transaction.begin_batch(2U, 0U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(2U, 0x222U, { { 2U, { 5U, 6U, 7U, 8U } } });
	}
	auto second = first;
	second.generation = 2U;
	second.committed_batch_number = 2U;
	second.merge_fingerprint = 0x222U;
	second.catalog_generation = second.row_generation = second.page_generation = 2U;
	second.public_state_count = second.row_count = second.page_count = 2U;
	second.logical_value_count = 2U;
	transaction.set_merge_fingerprint(0x222U);
	transaction.commit_batch(second);
	EXPECT_TRUE(!transaction.batch_open());
	EXPECT_EQ(transaction.current_manifest().generation, 2U);
	MultiwayExternalBatchTransaction reopened(directory.path(), false);
	EXPECT_EQ(reopened.current_manifest().committed_batch_number, 2U);
}

TEST_CASE(multiway_external_batch_transaction_rolls_back_when_global_publish_fails)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_path = directory.path() / "catalog";
	const auto rows_path = directory.path() / "rows";
	const auto pages_path = directory.path() / "pages";
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 0x111U, { { 1U, { 1U, 2U, 3U, 4U } } });
	}
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 1U;
	first.merge_fingerprint = 0x111U;
	first.catalog_generation = first.row_generation = first.page_generation = 1U;
	publish_multiway_external_generation(directory.path(), first, false);
	MultiwayExternalBatchTransaction transaction(directory.path(), false);
	transaction.begin_batch(2U, 0x222U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(2U, 0x222U, { { 2U, { 5U, 6U, 7U, 8U } } });
	}
	auto second = first;
	second.generation = 2U;
	second.committed_batch_number = 2U;
	second.merge_fingerprint = 0x222U;
	second.catalog_generation = second.row_generation = second.page_generation = 2U;
	second.public_state_count = second.row_count = second.page_count = 2U;
	second.logical_value_count = 2U;
	std::ofstream(directory.path() / "TRAINING_CURRENT.tmp", std::ios::binary).put('x');
	bool commit_rejected = false;
	try
	{
		transaction.commit_batch(second);
	}
	catch (const std::runtime_error&)
	{
		commit_rejected = true;
	}
	EXPECT_TRUE(commit_rejected);
	transaction.abort_batch();
	MultiwayExternalBatchTransaction reopened(directory.path(), false);
	EXPECT_EQ(reopened.current_manifest().committed_batch_number, 1U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(!store.lookup(2U, payload));
		EXPECT_EQ(store.generation(), 1U);
	}
}

TEST_CASE(multiway_external_batch_transaction_recovers_unfinalized_merge_fingerprint)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_path = directory.path() / "catalog";
	const auto rows_path = directory.path() / "rows";
	const auto pages_path = directory.path() / "pages";
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 0x111U, { { 1U, { 1U, 2U, 3U, 4U } } });
	}
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 1U;
	first.merge_fingerprint = 0x111U;
	first.catalog_generation = first.row_generation = first.page_generation = 1U;
	publish_multiway_external_generation(directory.path(), first, false);
	{
		MultiwayExternalBatchTransaction transaction(directory.path(), false);
		transaction.begin_batch(2U, 0U);
		MultiwayExternalRecordStore rows(config(rows_path), 4U);
		rows.append_batch(2U, 0x222U, { { 2U, { 5U, 6U, 7U, 8U } } });
	}
	MultiwayExternalBatchTransaction recovered(directory.path(), false);
	EXPECT_EQ(recovered.current_manifest().committed_batch_number, 1U);
	MultiwayExternalRecordStore rows(config(rows_path), 4U);
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(!rows.lookup(2U, payload));
	EXPECT_EQ(rows.generation(), 1U);
}

TEST_CASE(multiway_external_training_storage_commits_components_atomically)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	const auto catalog_record_width = static_cast<std::uint64_t>(external_public_catalog_record_size()) + 8U;
	catalog_config.maximum_wal_bytes = 48U + catalog_record_width;
	catalog_config.segment_target_bytes = catalog_record_width;
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	page_config.compaction_scratch_bytes = 32768U;
	MultiwayPackedPublicNode node{};
	node.id.value = 1U;
	MultiwayPublicStateDescriptor descriptor{};
	descriptor.id = node.id;
	MultiwayPublicStateDescriptor second_descriptor{};
	second_descriptor.id.value = 2U;
	const MultiwaySparseRowShape shape{ { node.id, 0 }, 2U, 2U };
	std::uint64_t committed_content_hash = 0U;
	{
		MultiwayExternalTrainingStorage storage(directory.path(), catalog_config,
			row_config, page_config, 16U, 65536U, 8U, false, 0U, 4096U, 4096U);
		storage.begin_batch(1U);
		storage.append_discovered_catalog(0x101U, { descriptor, second_descriptor }, { 1U, 1U });
		storage.admit_rows(0x102U, { shape });
		storage.begin_page_batch();
		MultiwayExternalRowBinding binding{};
		EXPECT_TRUE(storage.compact_storage().lookup_row_for_coordinator(shape.infoset, binding));
		EXPECT_THROW(storage.compact_storage().lookup_row(shape.infoset, binding), std::logic_error);
		EXPECT_EQ(binding.public_state(), node.id);
		EXPECT_EQ(binding.seat(), 0);
		EXPECT_EQ(binding.bucket_count(), shape.bucket_count);
		EXPECT_EQ(binding.action_count(), shape.action_count);
		EXPECT_EQ(binding.first_page_id(), 1U);
		EXPECT_EQ(binding.page_count(), 1U);
		auto page = storage.compact_storage().pin_bucket(binding, 1U, true);
		storage.compact_storage().apply_delta(page, 1U, 2.0, 3.0);
		storage.compact_storage().unpin_bucket(page);
		EXPECT_TRUE(!storage.compact_storage().lookup_row_for_coordinator({ { 99U }, 0 }, binding));
		EXPECT_EQ(binding.public_state().value, 0U);
		EXPECT_EQ(binding.seat(), -1);
		EXPECT_EQ(binding.bucket_count(), 0U);
		storage.commit_batch(0xabcU, 1U, 4U);
		EXPECT_TRUE(storage.compact_storage().lookup_row(shape.infoset, binding));
		EXPECT_EQ(storage.current_manifest().generation, 1U);
		EXPECT_EQ(storage.current_manifest().public_state_count, 2U);
		EXPECT_EQ(storage.current_manifest().row_count, 1U);
		EXPECT_EQ(storage.current_manifest().page_count, 1U);
		EXPECT_EQ(storage.current_manifest().logical_value_count, 4U);
		EXPECT_TRUE(storage.current_manifest().content_hash != 0U);
		committed_content_hash = storage.current_manifest().content_hash;
	}
	{
		MultiwayExternalTrainingStorage reopened(directory.path(), catalog_config,
			row_config, page_config, 16U, 65536U, 8U, false, 0U, 4096U, 4096U);
		EXPECT_EQ(reopened.current_manifest().committed_batch_number, 1U);
		EXPECT_EQ(reopened.current_manifest().content_hash, committed_content_hash);
		EXPECT_TRUE(reopened.catalog().contains(node.id));
		MultiwayExternalRowBinding binding{};
		EXPECT_TRUE(reopened.compact_storage().lookup_row(shape.infoset, binding));
		std::array<double, 2U> average{};
		reopened.compact_storage().average_strategy_into(binding, 1U,
			average.data(), average.size());
		EXPECT_EQ(average[0], 0.0);
		EXPECT_EQ(average[1], 1.0);
		reopened.begin_batch(2U);
		MultiwayPackedPublicNode child{};
		child.id.value = 3U;
		child.parent_id = node.id;
		MultiwayPublicStateDescriptor child_descriptor{};
		child_descriptor.id = child.id;
		MultiwayPublicStateDescriptor second_child_descriptor{};
		second_child_descriptor.id.value = 4U;
		second_child_descriptor.parent_id = node.id;
		const MultiwaySparseRowShape child_shape{ { child.id, 1 }, 1U, 1U };
		reopened.append_discovered_catalog(0x201U,
			{ child_descriptor, second_child_descriptor }, { 1U, 1U });
		reopened.admit_rows(0x202U, { child_shape });
		reopened.begin_page_batch();
		MultiwayExternalRowBinding child_binding{};
		EXPECT_TRUE(reopened.compact_storage().lookup_row_for_coordinator(child_shape.infoset, child_binding));
		auto dirty_page = reopened.compact_storage().pin_bucket(child_binding, 0U, true);
		reopened.compact_storage().apply_delta(dirty_page, 0U, 1.0, 1.0);
		reopened.compact_storage().unpin_bucket(dirty_page);
		std::ofstream(directory.path() / "TRAINING_CURRENT.tmp", std::ios::binary).put('x');
		bool publication_failed = false;
		try
		{
			reopened.commit_batch(0xdefU, 2U, 5U);
		}
		catch (const std::runtime_error&)
		{
			publication_failed = true;
		}
		EXPECT_TRUE(publication_failed);
		reopened.abort_batch();
		EXPECT_EQ(reopened.current_manifest().generation, 1U);
		EXPECT_EQ(reopened.current_manifest().content_hash, committed_content_hash);
		EXPECT_TRUE(!reopened.catalog().contains(child.id));
		EXPECT_TRUE(!reopened.catalog().contains(second_child_descriptor.id));
		EXPECT_TRUE(!reopened.compact_storage().lookup_row(child_shape.infoset, child_binding));
	}
}

TEST_CASE(multiway_external_catalog_splits_a_batch_to_respect_the_disk_amplification_bound)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	MultiwayPublicStateDescriptor root{};
	root.id.value = 1U;
	std::vector<MultiwayPublicStateDescriptor> baseline_states;
	for (std::uint64_t id = 2U; id <= 4U; ++id)
	{
		MultiwayPublicStateDescriptor state{};
		state.id.value = id;
		baseline_states.push_back(state);
	}
	{
		MultiwayExternalTrainingStorage seed(directory.path(), catalog_config, row_config,
			page_config, 16U, 65536U, 8U, false);
		seed.initialize_root(root);
		seed.begin_batch(2U);
		seed.append_discovered_catalog(0x201U, baseline_states,
			std::vector<std::uint8_t>(baseline_states.size(), 1U));
		seed.begin_page_batch();
		seed.commit_batch(0x202U, 0U, 0U);
	}
	catalog_config.disk_amplification_limit = 3U;
	row_config.disk_amplification_limit = 3U;
	page_config.disk_amplification_limit = 3U;
	MultiwayExternalTrainingStorage storage(directory.path(), catalog_config, row_config,
		page_config, 16U, 65536U, 8U, false);
	std::vector<MultiwayPublicStateDescriptor> appended_states;
	for (std::uint64_t id = 5U; id <= 12U; ++id)
	{
		MultiwayPublicStateDescriptor state{};
		state.id.value = id;
		appended_states.push_back(state);
	}
	storage.begin_batch(3U);
	storage.append_discovered_catalog(0x301U, appended_states,
		std::vector<std::uint8_t>(appended_states.size(), 1U));
	const auto publications = storage.catalog().stats().publications;
	EXPECT_TRUE(publications > 1U);
	storage.begin_page_batch();
	storage.commit_batch(0x302U, 0U, 0U);
	EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * storage.telemetry().disk_usage.live_segment_bytes);
}

TEST_CASE(multiway_external_training_admits_first_catalog_record_within_three_x_bound)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	for (auto* component : { &catalog_config, &row_config, &page_config })
	{
		component->disk_amplification_limit = 3U;
		component->synchronous_durability = true;
	}
	MultiwayPublicStateDescriptor root{};
	root.id.value = 1U;
	MultiwayPublicStateDescriptor child{};
	child.id.value = 2U;
	child.parent_id = root.id;

	MultiwayExternalTrainingStorage storage(directory.path(), catalog_config,
		row_config, page_config, 16U, 65536U, 8U, true);
	storage.initialize_root(root);
	EXPECT_THROW(storage.catalog().append_discovered_batch(2U, 0x201U,
					 { child }, { 1U }),
		std::logic_error);
	storage.begin_batch(2U);
	// This is the one-record boundary: only segment/index and component-manifest
	// staging remain after the durable aggregate journal is counted once.
	storage.append_discovered_catalog(0x201U, { child }, { 1U });
	EXPECT_TRUE(std::filesystem::exists(directory.path() / "TRAINING_BATCH.wal"));
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "catalog" / "BATCH.wal"));
	EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * storage.telemetry().disk_usage.live_segment_bytes);
	storage.begin_page_batch();
	storage.commit_batch(0x202U, 0U, 0U);
	EXPECT_TRUE(storage.catalog().contains(child.id));
	EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * storage.telemetry().disk_usage.live_segment_bytes);
}

TEST_CASE(multiway_external_training_journal_recovers_bounded_append_without_component_wal)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	for (auto* component : { &catalog_config, &row_config, &page_config })
	{
		component->disk_amplification_limit = 3U;
		component->synchronous_durability = true;
	}
	MultiwayPublicStateDescriptor root{};
	root.id.value = 1U;
	MultiwayPublicStateDescriptor child{};
	child.id.value = 2U;
	child.parent_id = root.id;
	{
		MultiwayExternalTrainingStorage interrupted(directory.path(), catalog_config,
			row_config, page_config, 16U, 65536U, 8U, true);
		interrupted.initialize_root(root);
		interrupted.begin_batch(2U);
		interrupted.append_discovered_catalog(0x201U, { child }, { 1U });
		EXPECT_TRUE(!std::filesystem::exists(directory.path() / "catalog" / "BATCH.wal"));
	}
	MultiwayExternalTrainingStorage recovered(directory.path(), catalog_config,
		row_config, page_config, 16U, 65536U, 8U, true);
	EXPECT_EQ(recovered.current_manifest().committed_batch_number, 1U);
	EXPECT_TRUE(!recovered.catalog().contains(child.id));
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "TRAINING_BATCH.wal"));
	EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * recovered.telemetry().disk_usage.live_segment_bytes);
}

TEST_CASE(multiway_external_training_rejects_aggregate_manifest_peak_over_three_x)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	for (auto* component : { &catalog_config, &row_config, &page_config })
	{
		component->disk_amplification_limit = 3U;
		component->synchronous_durability = true;
	}
	MultiwayPublicStateDescriptor root{};
	root.id.value = 1U;
	MultiwayExternalTrainingStorage storage(directory.path(), catalog_config,
		row_config, page_config, 16U, 65536U, 8U, true);
	storage.initialize_root(root);
	std::array<char, 450U> padding{};
	std::ofstream padding_file(directory.path() / "budget_fill.bin", std::ios::binary);
	padding_file.write(padding.data(), static_cast<std::streamsize>(padding.size()));
	padding_file.close();
	EXPECT_TRUE(padding_file.good());
	storage.begin_batch(2U);
	storage.begin_page_batch();
	EXPECT_THROW(storage.commit_batch(0x202U, 0U, 0U), std::length_error);
	EXPECT_TRUE(std::filesystem::exists(directory.path() / "TRAINING_BATCH.wal"));
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "TRAINING_BATCH.tmp"));
	storage.abort_batch();
	EXPECT_EQ(storage.current_manifest().committed_batch_number, 1U);
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "TRAINING_BATCH.wal"));
}

TEST_CASE(multiway_external_training_bounds_staged_bytes_and_recovers_chunked_catalog_runs)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	catalog_config.cache_bytes = 65536U;
	catalog_config.maximum_wal_bytes = 65536U;
	catalog_config.segment_target_bytes = 65536U;
	catalog_config.compaction_scratch_bytes = 65536U;
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	catalog_config.synchronous_durability = true;
	row_config.synchronous_durability = true;
	page_config.synchronous_durability = true;
	page_config.compaction_scratch_bytes = 65536U;

	MultiwayPublicStateDescriptor root{};
	root.id.value = 1U;
	std::vector<MultiwayPublicStateDescriptor> baseline_states;
	for (std::uint64_t id = 2U; id <= 4U; ++id)
	{
		MultiwayPublicStateDescriptor state{};
		state.id.value = id;
		baseline_states.push_back(state);
	}
	{
		MultiwayExternalTrainingStorage seed(directory.path(), catalog_config, row_config,
			page_config, 16U, 65536U, 8U, true);
		seed.initialize_root(root);
		seed.begin_batch(2U);
		seed.append_discovered_catalog(0x201U, baseline_states,
			std::vector<std::uint8_t>(baseline_states.size(), 1U));
		seed.begin_page_batch();
		seed.commit_batch(0x202U, 0U, 0U);
	}

	auto bounded_catalog_config = catalog_config;
	auto bounded_row_config = row_config;
	auto bounded_page_config = page_config;
	bounded_catalog_config.disk_amplification_limit = 3U;
	bounded_row_config.disk_amplification_limit = 3U;
	bounded_page_config.disk_amplification_limit = 3U;
	std::vector<MultiwayPublicStateDescriptor> appended_states;
	for (std::uint64_t id = 5U; id < 133U; ++id)
	{
		MultiwayPublicStateDescriptor state{};
		state.id.value = id;
		appended_states.push_back(state);
	}
	const auto appended_flags = std::vector<std::uint8_t>(appended_states.size(), 1U);
	std::uint64_t committed_hash = 0U;

	{
		MultiwayExternalTrainingStorage interrupted(directory.path(), bounded_catalog_config,
			bounded_row_config, bounded_page_config, 16U, 65536U, 8U, true);
		interrupted.begin_batch(3U);
		interrupted.append_discovered_catalog(0x301U, appended_states, appended_flags);
		interrupted.compact_components();
		std::size_t catalog_run_files = 0U;
		for (const auto& entry : std::filesystem::directory_iterator(directory.path() / "catalog"))
			if (entry.is_regular_file() && entry.path().extension() == ".dat" && entry.path().filename().string().rfind("run_", 0U) == 0U)
				++catalog_run_files;
		// The final all-store merge retains its two rollback inputs. Earlier
		// uncommitted suffix intermediates must already have been removed.
		EXPECT_EQ(catalog_run_files, interrupted.catalog().stats().run_count + bounded_catalog_config.compaction_fan_in);
		const auto interrupted_telemetry = interrupted.telemetry();
		EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * interrupted_telemetry.disk_usage.live_segment_bytes);
	}
	{
		MultiwayExternalTrainingStorage recovered(directory.path(), bounded_catalog_config,
			bounded_row_config, bounded_page_config, 16U, 65536U, 8U, true);
		EXPECT_EQ(recovered.current_manifest().committed_batch_number, 2U);
		EXPECT_EQ(recovered.catalog().record_count(), 4U);
		MultiwayPackedPublicNode absent{};
		EXPECT_TRUE(!recovered.catalog().lookup({ 5U }, absent));

		const auto prior_publications = recovered.catalog().stats().publications;
		recovered.begin_batch(3U);
		recovered.append_discovered_catalog(0x301U, appended_states, appended_flags);
		recovered.compact_components();
		recovered.begin_page_batch();
		recovered.commit_batch(0x302U, 0U, 0U);
		const auto telemetry = recovered.telemetry();
		EXPECT_EQ(recovered.catalog().record_count(), 132U);
		EXPECT_TRUE(telemetry.catalog.publications - prior_publications > 1U);
		EXPECT_TRUE(telemetry.catalog.run_count <= bounded_catalog_config.compaction_fan_in);
		EXPECT_TRUE(telemetry.disk_usage.live_segment_bytes > 0U);
		EXPECT_TRUE(external_tree_bytes(directory.path()) <= 3U * telemetry.disk_usage.live_segment_bytes);
		committed_hash = recovered.catalog().content_hash();
		MultiwayPackedPublicNode last{};
		EXPECT_TRUE(recovered.catalog().lookup({ 132U }, last));
		EXPECT_EQ(last.id.value, 132U);
	}
	MultiwayExternalTrainingStorage reopened(directory.path(), bounded_catalog_config,
		bounded_row_config, bounded_page_config, 16U, 65536U, 8U, true);
	EXPECT_EQ(reopened.catalog().record_count(), 132U);
	EXPECT_EQ(reopened.catalog().content_hash(), committed_hash);
	MultiwayPackedPublicNode reopened_last{};
	EXPECT_TRUE(reopened.catalog().lookup({ 132U }, reopened_last));
	EXPECT_EQ(reopened_last.id.value, 132U);
}

TEST_CASE(multiway_external_batched_pages_recover_uncommitted_flush_and_checkpoint)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_config = config(directory.path() / "catalog");
	const auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	page_config.compaction_scratch_bytes = 32768U;
	const MultiwaySparseRowShape shape{ { { 0x1234U }, 0 }, 2U, 2U };
	const auto checkpoint_path = directory.path() / "checkpoint.bin";
	{
		MultiwayExternalTrainingStorage storage(directory.path(), catalog_config, row_config,
			page_config, 1U, 65536U, 8U, false);
		MultiwayPublicStateDescriptor root{};
		root.id = shape.infoset.public_state;
		root.canonical_history_id = 0x5678U;
		storage.initialize_root(root);
		storage.begin_batch(storage.next_batch_number());
		storage.admit_rows(0x10U, { shape });
		storage.begin_page_batch();
		MultiwayExternalRowBinding row;
		EXPECT_TRUE(storage.compact_storage().lookup_row_for_coordinator(shape.infoset, row));
		for (std::uint32_t bucket = 0U; bucket < 2U; ++bucket)
			storage.compact_storage().apply_delta(row, bucket, 0U, 1.0 + bucket, 1.0);
		storage.commit_batch(0x11U, 1U, 4U);
		const auto checkpoint = make_multiway_external_checkpoint_manifest(
			directory.path(), 11U, 12U, 13U, 14U, 1U);
		EXPECT_EQ(checkpoint.segments[2].size(), 1U);
		EXPECT_EQ(checkpoint.segments[2][0].record_count, 2U);
		save_multiway_external_checkpoint_manifest(checkpoint_path, directory.path(), checkpoint, false);
		storage.begin_batch(storage.next_batch_number());
		storage.begin_page_batch();
		for (std::uint32_t bucket = 0U; bucket < 2U; ++bucket)
			storage.compact_storage().apply_delta(row, bucket, 1U, 4.0, 1.0);
		storage.compact_storage().flush_page_batch_and_continue();
		// Leave the aggregate transaction open to exercise restart recovery.
	}
	MultiwayExternalTrainingStorage recovered(directory.path(), catalog_config, row_config,
		page_config, 1U, 65536U, 8U, false);
	EXPECT_EQ(recovered.current_manifest().generation, 2U);
	MultiwayExternalRowBinding row;
	EXPECT_TRUE(recovered.compact_storage().lookup_row(shape.infoset, row));
	for (std::uint32_t bucket = 0U; bucket < 2U; ++bucket)
	{
		auto page = recovered.compact_storage().pin_bucket(row, bucket, false);
		EXPECT_EQ(page.page.regrets[0], static_cast<std::int32_t>((1U + bucket) * 1024U));
		EXPECT_EQ(page.page.regrets[page.page.action_stride], 0);
		recovered.compact_storage().unpin_bucket(page);
	}
	const auto checkpoint = load_multiway_external_checkpoint_manifest(
		checkpoint_path, directory.path(), 11U, 12U, 13U, 14U);
	EXPECT_EQ(checkpoint.generation.generation, 2U);
	EXPECT_EQ(checkpoint.segments[2].size(), 1U);
	EXPECT_EQ(checkpoint.segments[2][0].record_count, 2U);
}

TEST_CASE(multiway_external_training_rolls_back_when_publication_observer_fails)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.compaction_scratch_bytes = 32768U;
	MultiwayExternalTrainingStorage storage(directory.path(), config(directory.path() / "catalog"),
		config(directory.path() / "rows"), page_config, 16U, 65536U, 8U, false,
		0U, 4096U, 4096U);
	MultiwayPublicStateDescriptor root{};
	root.id.value = 0x1234U;
	root.canonical_history_id = 0x5678U;
	storage.initialize_root(root);
	storage.set_publication_observer([](void*, std::uint32_t component,
										 std::uint64_t, std::uint64_t, std::uint64_t) {
		if (component == 2U)
			throw std::runtime_error("injected observer failure");
	},
		nullptr);
	const MultiwaySparseRowShape shape{ { root.id, 0 }, 1U, 2U };
	storage.begin_batch(storage.next_batch_number());
	storage.admit_rows(0x10U, { shape });
	storage.begin_page_batch();
	MultiwayExternalRowBinding binding;
	EXPECT_TRUE(storage.compact_storage().lookup_row_for_coordinator(shape.infoset, binding));
	storage.compact_storage().apply_delta(binding, 0U, 0U, 1.0, 1.0);
	EXPECT_THROW(storage.commit_batch(0x11U, 1U, 2U), std::runtime_error);
	storage.abort_batch();
	EXPECT_EQ(storage.current_manifest().generation, 1U);
	EXPECT_TRUE(!storage.compact_storage().lookup_row(shape.infoset, binding));
}

TEST_CASE(multiway_external_training_storage_seeds_root_as_a_durable_generation)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto catalog_config = config(directory.path() / "catalog");
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	page_config.compaction_scratch_bytes = 32768U;
	MultiwayPublicStateDescriptor root{};
	root.id.value = 0x1234U;
	root.canonical_history_id = 0x5678U;
	{
		MultiwayExternalTrainingStorage storage(directory.path(), catalog_config,
			row_config, page_config, 16U, 65536U, 8U, false);
		storage.initialize_root(root);
		EXPECT_EQ(storage.current_manifest().generation, 1U);
		EXPECT_EQ(storage.current_manifest().committed_batch_number, 1U);
		EXPECT_EQ(storage.current_manifest().public_state_count, 1U);
		EXPECT_EQ(storage.current_manifest().row_count, 0U);
		EXPECT_EQ(storage.next_batch_number(), 2U);
		storage.initialize_root(root);
		EXPECT_EQ(storage.current_manifest().generation, 1U);
	}
	MultiwayExternalTrainingStorage reopened(directory.path(), catalog_config,
		row_config, page_config, 16U, 65536U, 8U, false);
	reopened.initialize_root(root);
	EXPECT_EQ(reopened.next_batch_number(), 2U);
	auto conflicting_root = root;
	conflicting_root.canonical_history_id++;
	EXPECT_THROW(reopened.initialize_root(conflicting_root), std::invalid_argument);
}

TEST_CASE(multiway_external_training_generation_hash_is_deterministic)
{
	using namespace texas::solver::multiway;
	const auto run = [] {
		TestDirectory directory;
		auto catalog_config = config(directory.path() / "catalog");
		auto row_config = config(directory.path() / "rows");
		auto page_config = config(directory.path() / "pages");
		page_config.compaction_scratch_bytes = 32768U;
		MultiwayPackedPublicNode node{};
		node.id.value = 1U;
		MultiwayPublicStateDescriptor descriptor{};
		descriptor.id = node.id;
		const MultiwaySparseRowShape shape{ { node.id, 0 }, 2U, 2U };
		MultiwayExternalTrainingStorage storage(directory.path(), catalog_config,
			row_config, page_config, 16U, 65536U, 8U, false);
		storage.begin_batch(1U);
		storage.append_catalog(0x101U, { node }, { descriptor });
		storage.admit_rows(0x102U, { shape });
		storage.begin_page_batch();
		MultiwayExternalRowBinding binding{};
		EXPECT_TRUE(storage.compact_storage().lookup_row_for_coordinator(shape.infoset, binding));
		auto page = storage.compact_storage().pin_bucket(binding, 1U, true);
		storage.compact_storage().apply_delta(page, 1U, 2.0, 3.0);
		storage.compact_storage().unpin_bucket(page);
		storage.commit_batch(0xabcU, 1U, 4U);
		return storage.current_manifest().content_hash;
	};
	EXPECT_EQ(run(), run());
}

TEST_CASE(multiway_external_batch_transaction_keeps_published_generation_after_cleanup_failure)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto catalog_path = directory.path() / "catalog";
	const auto rows_path = directory.path() / "rows";
	const auto pages_path = directory.path() / "pages";
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 0x111U, { { 1U, { 1U, 2U, 3U, 4U } } });
	}
	MultiwayExternalGenerationManifest first{};
	first.generation = 1U;
	first.committed_batch_number = 1U;
	first.merge_fingerprint = 0x111U;
	first.catalog_generation = first.row_generation = first.page_generation = 1U;
	first.public_state_count = first.row_count = first.page_count = 1U;
	first.logical_value_count = 1U;
	publish_multiway_external_generation(directory.path(), first, false);
	MultiwayExternalBatchTransaction transaction(directory.path(), false);
	transaction.begin_batch(2U, 0x222U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(2U, 0x222U, { { 2U, { 5U, 6U, 7U, 8U } } });
	}
	auto second = first;
	second.generation = 2U;
	second.committed_batch_number = 2U;
	second.merge_fingerprint = 0x222U;
	second.catalog_generation = second.row_generation = second.page_generation = 2U;
	second.public_state_count = second.row_count = second.page_count = 2U;
	second.logical_value_count = 2U;
	const auto catalog_backup = directory.path() / "CATALOG_CURRENT.previous";
	std::filesystem::remove(catalog_backup);
	std::filesystem::create_directory(catalog_backup);
	std::ofstream(catalog_backup / "held", std::ios::binary).put('x');
	bool cleanup_failed = false;
	try
	{
		transaction.commit_batch(second);
	}
	catch (const std::runtime_error&)
	{
		cleanup_failed = true;
	}
	EXPECT_TRUE(cleanup_failed);
	MultiwayExternalBatchTransaction reopened(directory.path(), false);
	EXPECT_EQ(reopened.current_manifest().committed_batch_number, 2U);
	for (const auto& path : { catalog_path, rows_path, pages_path })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(store.lookup(2U, payload));
		EXPECT_EQ(store.generation(), 2U);
	}
}

TEST_CASE(multiway_external_public_node_codec_is_packed_and_deterministic)
{
	using namespace texas::solver::multiway;
	MultiwayPackedPublicNode node{};
	node.id.value = 0x0102030405060708ULL;
	node.parent_id.value = 17U;
	node.canonical_history_id = 0x8877665544332211ULL;
	node.betting.seat_count = 6U;
	node.betting.current_player = 4;
	node.betting.last_aggressor = 2;
	node.betting.current_bet = 1200;
	node.betting.last_full_raise_size = 600;
	node.betting.big_blind = 100;
	node.betting.street = texas::core::Street::Turn;
	node.betting.stacks[0] = 50000;
	node.betting.folded[3] = 1U;
	node.board = { 1U, 2U, 3U, 4U, 5U };
	node.board_count = 5U;
	node.board_runout.remaining_board_cards = 1U;
	node.board_runout.chance_only_runout = true;
	node.incoming_kind = MultiwayPublicParentEdgeKind::BettingAction;
	node.incoming_action.action_index = 3U;
	node.incoming_action.target_street_contribution = 1200;
	node.incoming_action.action_menu_id = 0x123456789ULL;
	node.incoming_actor = 4;
	node.dealt_card = 7U;
	node.dealt_cards = { 7U, 8U, 9U };
	node.dealt_card_count = 3U;
	node.transition_board = { 1U, 2U, 3U, 4U, 5U };
	node.transition_board_count = 5U;
	node.legal_menu_handle = 19U;

	std::vector<std::uint8_t> encoded;
	encode_external_public_node(node, encoded);
	EXPECT_EQ(encoded.size(), external_public_node_record_size());
	EXPECT_TRUE(encoded.size() < sizeof(MultiwayPackedPublicNode));
	MultiwayPackedPublicNode decoded{};
	EXPECT_TRUE(decode_external_public_node(encoded.data(), encoded.size(), decoded));
	std::vector<std::uint8_t> reencoded;
	encode_external_public_node(decoded, reencoded);
	EXPECT_TRUE(reencoded == encoded);
	encoded[0] ^= 1U;
	EXPECT_TRUE(!decode_external_public_node(encoded.data(), encoded.size(), decoded));
}

TEST_CASE(multiway_external_catalog_splits_batches_to_wal_and_segment_bounds)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto bounded_config = config(directory.path());
	const auto record_width = static_cast<std::uint64_t>(external_public_catalog_record_size()) + 8U;
	bounded_config.maximum_wal_bytes = 48U + record_width;
	bounded_config.segment_target_bytes = 2U * record_width;
	MultiwayPackedPublicNode first{};
	first.id.value = 1U;
	MultiwayPackedPublicNode second{};
	second.id.value = 2U;
	MultiwayExternalPublicCatalog catalog(bounded_config, 4U);
	catalog.append_batch(1U, 0x77U, { first, second });
	EXPECT_EQ(catalog.record_count(), 2U);
	EXPECT_EQ(catalog.generation(), 2U);
	MultiwayPackedPublicNode loaded{};
	EXPECT_TRUE(catalog.lookup(first.id, loaded));
	EXPECT_EQ(loaded.id, first.id);
	EXPECT_TRUE(catalog.lookup(second.id, loaded));
	EXPECT_EQ(loaded.id, second.id);
	{
		MultiwayExternalPublicCatalog reopened(bounded_config, 4U);
		EXPECT_EQ(reopened.record_count(), 2U);
		EXPECT_EQ(reopened.generation(), 2U);
		EXPECT_TRUE(reopened.lookup(second.id, loaded));
		EXPECT_EQ(loaded.id, second.id);
	}
}

TEST_CASE(multiway_external_public_catalog_reconstructs_parent_first_after_restart)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayPackedPublicNode root{};
	root.id.value = 1U;
	MultiwayPackedPublicNode child{};
	child.id.value = 2U;
	child.parent_id.value = root.id.value;
	{
		MultiwayExternalPublicCatalog catalog(config(directory.path()), 8U);
		catalog.append_batch(1U, 0x44U, { root, child });
		EXPECT_EQ(catalog.record_count(), 2U);
		EXPECT_TRUE(catalog.contains(child.id));
		MultiwayPublicStateDescriptor root_candidate{};
		root_candidate.id = root.id;
		MultiwayPublicStateDescriptor child_candidate{};
		child_candidate.id = child.id;
		MultiwayPublicStateDescriptor new_candidate{};
		new_candidate.id.value = 3U;
		std::vector<std::uint8_t> new_flags;
		std::vector<MultiwayPackedPublicNode> existing_nodes;
		catalog.classify_batch({ root_candidate, child_candidate, new_candidate },
			new_flags, existing_nodes);
		EXPECT_EQ(new_flags, (std::vector<std::uint8_t>{ 0U, 0U, 1U }));
		std::vector<std::uint8_t> bounded_flags;
		catalog.classify_batch({ root_candidate, child_candidate, new_candidate }, bounded_flags);
		EXPECT_EQ(bounded_flags, new_flags);
		EXPECT_EQ(existing_nodes[0].id.value, root.id.value);
		EXPECT_EQ(existing_nodes[1].id.value, child.id.value);
		EXPECT_EQ(existing_nodes[2].id.value, 0U);
		catalog.append_discovered_batch(2U, 0x46U,
			{ root_candidate, child_candidate, new_candidate }, new_flags);
		EXPECT_EQ(catalog.record_count(), 3U);
		EXPECT_TRUE(catalog.contains(new_candidate.id));
		bool existing_classified_new_rejected = false;
		try
		{
			catalog.append_discovered_batch(3U, 0x48U, { child_candidate }, { 1U });
		}
		catch (const std::invalid_argument&)
		{
			existing_classified_new_rejected = true;
		}
		EXPECT_TRUE(existing_classified_new_rejected);
		EXPECT_EQ(catalog.record_count(), 3U);
		MultiwayPublicStateDescriptor missing_candidate{};
		missing_candidate.id.value = 4U;
		bool stale_classification_rejected = false;
		try
		{
			catalog.append_discovered_batch(3U, 0x47U, { missing_candidate }, { 0U });
		}
		catch (const std::invalid_argument&)
		{
			stale_classification_rejected = true;
		}
		EXPECT_TRUE(stale_classification_rejected);
		bool unsorted_rejected = false;
		try
		{
			catalog.classify_batch({ child_candidate, root_candidate }, new_flags, existing_nodes);
		}
		catch (const std::invalid_argument&)
		{
			unsorted_rejected = true;
		}
		EXPECT_TRUE(unsorted_rejected);
		std::vector<MultiwayPackedPublicNode> chain;
		EXPECT_TRUE(catalog.reconstruct_chain(child.id, chain));
		EXPECT_EQ(chain.size(), 2U);
		EXPECT_EQ(chain[0].id.value, root.id.value);
		EXPECT_EQ(chain[1].id.value, child.id.value);
		std::size_t empty_menu_count = 99U;
		EXPECT_TRUE(catalog.lookup_menu(child.id, nullptr, 0U, empty_menu_count));
		EXPECT_EQ(empty_menu_count, 0U);
		bool duplicate_rejected = false;
		try
		{
			catalog.append_batch(3U, 0x45U, { child });
		}
		catch (const std::invalid_argument&)
		{
			duplicate_rejected = true;
		}
		EXPECT_TRUE(duplicate_rejected);
	}
	MultiwayExternalPublicCatalog reopened(config(directory.path()), 8U);
	MultiwayPackedPublicNode found{};
	EXPECT_TRUE(reopened.lookup(child.id, found));
	EXPECT_EQ(found.parent_id.value, root.id.value);
}

TEST_CASE(multiway_external_public_catalog_persists_action_menus)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayPackedPublicNode root{};
	root.id.value = 11U;
	root.legal_menu_handle = 4U;
	MultiwayPublicStateDescriptor descriptor{};
	descriptor.id = root.id;
	descriptor.legal_actions = {
		{ texas::games::multiway::MultiwayAction::Check, 0U, 100, 0xabcU },
		{ texas::games::multiway::MultiwayAction::Bet, 1U, 300, 0xabcU }
	};
	{
		MultiwayExternalPublicCatalog catalog(config(directory.path()), 8U);
		catalog.append_discovered_batch(1U, 0x55U, { descriptor }, { 1U });
		MultiwayPackedPublicNode packed{};
		EXPECT_TRUE(catalog.lookup(root.id, packed));
		EXPECT_EQ(packed.legal_menu_handle, 0U);
		std::array<MultiwayActionDescriptor, MULTIWAY_MAX_ABSTRACTED_ACTIONS> actions{};
		std::size_t action_count = 0U;
		EXPECT_TRUE(catalog.lookup_menu(root.id, actions.data(), actions.size(), action_count));
		EXPECT_EQ(action_count, descriptor.legal_actions.size());
		for (std::size_t index = 0U; index < action_count; ++index)
			EXPECT_EQ(actions[index], descriptor.legal_actions[index]);
	}
	MultiwayExternalPublicCatalog reopened(config(directory.path()), 8U);
	std::array<MultiwayActionDescriptor, MULTIWAY_MAX_ABSTRACTED_ACTIONS> actions{};
	std::size_t action_count = 0U;
	EXPECT_TRUE(reopened.lookup_menu(root.id, actions.data(), actions.size(), action_count));
	EXPECT_EQ(action_count, 2U);
	EXPECT_EQ(actions[0].action_menu_id, 0xabcU);
	MultiwayPublicStateDescriptor reconstructed{};
	EXPECT_TRUE(reopened.reconstruct(root.id, reconstructed));
	EXPECT_EQ(reconstructed.id.value, descriptor.id.value);
	EXPECT_EQ(reconstructed.legal_actions.size(), descriptor.legal_actions.size());
	for (std::size_t index = 0U; index < descriptor.legal_actions.size(); ++index)
		EXPECT_EQ(reconstructed.legal_actions[index], descriptor.legal_actions[index]);
	EXPECT_EQ(external_public_catalog_record_size(), external_public_node_record_size() + 156U);
}

TEST_CASE(multiway_external_row_index_preserves_full_ids_and_deterministic_page_ranges)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	std::uint64_t next_page_id = 1U;
	{
		MultiwayExternalRowIndex rows(config(directory.path()), 16U);
		rows.append_batch(1U, 0x77U, {
										 { { { 10U }, 0 }, 17U, 3U },
										 { { { 10U }, 1 }, 17U, 2U },
										 { { { 20U }, 2 }, 16U, 1U },
									 },
			next_page_id);
		EXPECT_EQ(next_page_id, 6U);
		MultiwayExternalRowMetadata metadata{};
		EXPECT_TRUE(rows.lookup({ 10U }, 1, metadata));
		EXPECT_EQ(metadata.bucket_count, 17U);
		EXPECT_EQ(metadata.action_count, 2U);
		EXPECT_EQ(metadata.first_page_id, 3U);
		EXPECT_EQ(metadata.page_count, 2U);
		MultiwayExternalRowPage page{};
		EXPECT_TRUE(rows.locate_bucket({ 10U }, 1, 16U, page));
		EXPECT_EQ(page.page_id, 4U);
		EXPECT_EQ(page.page_index, 1U);
		EXPECT_EQ(page.bucket_count, 1U);
		EXPECT_EQ(page.action_count, 2U);
		EXPECT_TRUE(!rows.locate_bucket({ 10U }, 1, 17U, page));
		EXPECT_TRUE(!rows.lookup({ 10U }, 5, metadata));
		const auto lookups_before_batch = rows.stats().lookups;
		std::vector<MultiwayExternalRowMetadata> batch_metadata;
		rows.lookup_rows({
							 { { { 10U }, 0 }, 17U, 3U },
							 { { { 20U }, 2 }, 16U, 1U },
							 { { { 10U }, 1 }, 17U, 2U },
							 { { { 99U }, 0 }, 1U, 1U },
						 },
			batch_metadata);
		EXPECT_EQ(rows.stats().lookups - lookups_before_batch, 3U);
		EXPECT_EQ(batch_metadata.size(), 4U);
		EXPECT_EQ(batch_metadata[0].action_count, 3U);
		EXPECT_EQ(batch_metadata[0].bucket_count, 17U);
		EXPECT_EQ(batch_metadata[1].first_page_id, 5U);
		EXPECT_EQ(batch_metadata[2].first_page_id, 3U);
		EXPECT_EQ(batch_metadata[3].action_count, 0U);
		std::uint64_t unchanged_page_id = 6U;
		bool invalid_rejected = false;
		try
		{
			rows.append_batch(2U, 0x78U, {
											 { { { 30U }, 0 }, 1U, 1U },
											 { { { 30U }, 6 }, 1U, 1U },
										 },
				unchanged_page_id);
		}
		catch (const std::invalid_argument&)
		{
			invalid_rejected = true;
		}
		EXPECT_TRUE(invalid_rejected);
		EXPECT_EQ(unchanged_page_id, 6U);
		rows.append_batch(2U, 0x79U, {
										 { { { 30U }, 0 }, 1U, 1U },
										 { { { 25U }, 1 }, 1U, 1U },
									 },
			next_page_id);
		EXPECT_EQ(next_page_id, 8U);
		rows.append_batch(3U, 0x7aU,
			{ { { { 10U }, 2 }, 5U, 1U } }, next_page_id);
		EXPECT_EQ(next_page_id, 9U);
		rows.compact();
	}
	MultiwayExternalRowIndex reopened(config(directory.path()), 16U);
	EXPECT_EQ(reopened.next_page_id(), 9U);
	MultiwayExternalRowMetadata metadata{};
	EXPECT_TRUE(reopened.lookup({ 20U }, 2, metadata));
	EXPECT_EQ(metadata.first_page_id, 5U);
	EXPECT_EQ(metadata.page_count, 1U);
	EXPECT_TRUE(reopened.lookup({ 25U }, 1, metadata));
	EXPECT_EQ(metadata.first_page_id, 6U);
	EXPECT_TRUE(reopened.lookup({ 30U }, 0, metadata));
	EXPECT_EQ(metadata.first_page_id, 7U);
	EXPECT_TRUE(reopened.lookup({ 10U }, 0, metadata));
	EXPECT_EQ(metadata.first_page_id, 1U);
	EXPECT_TRUE(reopened.lookup({ 10U }, 1, metadata));
	EXPECT_EQ(metadata.first_page_id, 3U);
	EXPECT_TRUE(reopened.lookup({ 10U }, 2, metadata));
	EXPECT_EQ(metadata.first_page_id, 8U);
	OrderedRowCapture ordered_rows;
	EXPECT_TRUE(reopened.visit_ordered_rows(capture_ordered_row, &ordered_rows));
	EXPECT_EQ(ordered_rows.state_ids.size(), 6U);
	EXPECT_EQ(ordered_rows.state_ids[0], 10U);
	EXPECT_EQ(ordered_rows.seats[0], 0);
	EXPECT_EQ(ordered_rows.state_ids[1], 10U);
	EXPECT_EQ(ordered_rows.seats[1], 1);
	EXPECT_EQ(ordered_rows.state_ids[2], 10U);
	EXPECT_EQ(ordered_rows.seats[2], 2);
	EXPECT_EQ(ordered_rows.state_ids[3], 20U);
	EXPECT_EQ(ordered_rows.seats[3], 2);
	EXPECT_EQ(ordered_rows.state_ids[4], 25U);
	EXPECT_EQ(ordered_rows.state_ids[5], 30U);
	EXPECT_EQ(ordered_rows.rows[1].bucket_count, 17U);
}

TEST_CASE(multiway_external_row_directory_caches_full_states_and_falls_back_when_bounded)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	constexpr std::uint64_t directory_budget = 4096U;
	const auto capacity = MultiwayExternalRowIndex::directory_capacity_for_budgets(
		directory_budget, 0U);
	EXPECT_TRUE(capacity.resident_slots > 1U);
	EXPECT_TRUE(capacity.resident_bytes <= directory_budget);
	const auto maximum_capacity = MultiwayExternalRowIndex::directory_capacity_for_budgets(
		std::numeric_limits<std::uint64_t>::max(), std::numeric_limits<std::uint64_t>::max());
	EXPECT_TRUE(maximum_capacity.resident_bytes <= std::numeric_limits<std::uint64_t>::max());
	EXPECT_TRUE(maximum_capacity.staged_bytes <= std::numeric_limits<std::uint64_t>::max());
	const auto collision = row_directory_collision(capacity.resident_slots);
	std::vector<MultiwaySparseRowShape> admission = {
		{ { { collision.first }, 0 }, 3U, 2U },
		{ { { collision.second }, 1 }, 4U, 1U },
	};
	for (std::int32_t seat = 0; seat < 6; ++seat)
		admission.push_back({ { { 500U }, seat }, static_cast<std::uint32_t>(seat + 1), 2U });
	admission.push_back({ { { 600U }, 2 }, 7U, 1U });
	for (std::uint64_t state_id = 1000U; state_id < 1040U; ++state_id)
		admission.push_back({ { { state_id }, 0 }, 1U, 1U });
	auto row_config = config(directory.path());
	row_config.compaction_fan_in = 8U;
	row_config.compaction_scratch_bytes = 65536U;
	MultiwayExternalRowIndex rows(row_config, 16U, directory_budget);
	std::uint64_t next_page_id = 1U;
	rows.append_batch(1U, 0x811U,
		std::vector<MultiwaySparseRowShape>(admission.begin(), admission.begin() + 8), next_page_id);
	rows.append_batch(2U, 0x812U,
		std::vector<MultiwaySparseRowShape>(admission.begin() + 8, admission.begin() + 28), next_page_id);
	rows.append_batch(3U, 0x813U,
		std::vector<MultiwaySparseRowShape>(admission.begin() + 28, admission.begin() + 48), next_page_id);
	rows.append_batch(4U, 0x814U,
		std::vector<MultiwaySparseRowShape>(admission.begin() + 48, admission.end()), next_page_id);
	MultiwayExternalRowMetadata metadata{};
	EXPECT_TRUE(rows.lookup({ collision.first }, 0, metadata));
	EXPECT_TRUE(rows.lookup({ collision.second }, 1, metadata));
	for (std::int32_t seat = 0; seat < 6; ++seat)
	{
		EXPECT_TRUE(rows.lookup({ 500U }, seat, metadata));
		EXPECT_EQ(metadata.bucket_count, static_cast<std::uint32_t>(seat + 1));
	}
	EXPECT_TRUE(!rows.lookup({ 500U }, 6, metadata));
	EXPECT_TRUE(rows.lookup({ 600U }, 2, metadata));
	EXPECT_TRUE(!rows.lookup({ 600U }, 1, metadata));
	for (std::uint64_t state_id = 1000U; state_id < 1040U; ++state_id)
		EXPECT_TRUE(rows.lookup({ state_id }, 0, metadata));
	EXPECT_TRUE(rows.stats().lookups > 0U);

	rows.append_batch(5U, 0x815U, { { { { 600U }, 1 }, 9U, 3U } }, next_page_id);
	rows.append_batch(6U, 0x816U, { { { { 600U }, 3 }, 11U, 1U } }, next_page_id);
	EXPECT_TRUE(rows.lookup({ 600U }, 1, metadata));
	EXPECT_EQ(metadata.bucket_count, 9U);
	EXPECT_TRUE(rows.lookup({ 600U }, 2, metadata));
	EXPECT_EQ(metadata.bucket_count, 7U);
	EXPECT_TRUE(rows.lookup({ 600U }, 3, metadata));
	EXPECT_EQ(metadata.bucket_count, 11U);
	const std::vector<MultiwaySparseRowShape> queries = {
		{ { { collision.first }, 0 }, 0U, 0U },
		{ { { 500U }, 5 }, 0U, 0U },
		{ { { 600U }, 1 }, 0U, 0U },
		{ { { 600U }, 4 }, 0U, 0U },
		{ { { 1039U }, 0 }, 0U, 0U },
		{ { { 999999U }, 0 }, 0U, 0U },
	};
	std::vector<MultiwayExternalRowMetadata> bulk_metadata;
	rows.lookup_rows(queries, bulk_metadata);
	std::vector<MultiwayExternalRowMetadata> coordinator_compat_metadata;
	rows.lookup_rows_for_coordinator(queries, coordinator_compat_metadata);
	MultiwayExternalRowLookupScratch lookup_scratch;
	std::vector<MultiwayExternalRowMetadata> coordinator_metadata;
	rows.lookup_rows_for_coordinator(queries, coordinator_metadata, lookup_scratch);
	const auto query_capacity = lookup_scratch.queries().capacity();
	const auto state_id_capacity = lookup_scratch.sorted_state_ids().capacity();
	const auto full_state_capacity = lookup_scratch.states().capacity();
	EXPECT_TRUE(lookup_scratch.lookup_complete());
	EXPECT_TRUE(!lookup_scratch.includes_staged());
	EXPECT_EQ(lookup_scratch.index_identity(), rows.instance_identity());
	EXPECT_EQ(lookup_scratch.row_generation(), rows.generation());
	EXPECT_EQ(lookup_scratch.states().size(), std::size_t{ 5U });
	const auto full_state = std::lower_bound(lookup_scratch.states().begin(),
		lookup_scratch.states().end(), 500U,
		[](const auto& state, std::uint64_t state_id) { return state.state_id < state_id; });
	EXPECT_TRUE(full_state != lookup_scratch.states().end());
	EXPECT_EQ(full_state->seat_mask, 0x3fU);
	EXPECT_TRUE(full_state->record_present);
	EXPECT_EQ(full_state->seats[5U].bucket_count, 6U);
	const auto absent_state = std::lower_bound(lookup_scratch.states().begin(),
		lookup_scratch.states().end(), 999999U,
		[](const auto& state, std::uint64_t state_id) { return state.state_id < state_id; });
	EXPECT_TRUE(absent_state != lookup_scratch.states().end());
	EXPECT_TRUE(!absent_state->record_present);
	rows.lookup_rows_for_coordinator({}, coordinator_metadata, lookup_scratch);
	EXPECT_TRUE(coordinator_metadata.empty());
	rows.lookup_rows_for_coordinator(queries, coordinator_metadata, lookup_scratch);
	EXPECT_EQ(lookup_scratch.queries().capacity(), query_capacity);
	EXPECT_EQ(lookup_scratch.sorted_state_ids().capacity(), state_id_capacity);
	EXPECT_EQ(lookup_scratch.states().capacity(), full_state_capacity);
	EXPECT_EQ(bulk_metadata.size(), queries.size());
	EXPECT_EQ(coordinator_metadata.size(), bulk_metadata.size());
	EXPECT_EQ(coordinator_compat_metadata.size(), bulk_metadata.size());
	for (std::size_t index = 0U; index < queries.size(); ++index)
	{
		MultiwayExternalRowMetadata scalar_metadata{};
		EXPECT_EQ(rows.lookup(queries[index].infoset.public_state,
			queries[index].infoset.seat, scalar_metadata), bulk_metadata[index].bucket_count != 0U);
		EXPECT_EQ(scalar_metadata.bucket_count, bulk_metadata[index].bucket_count);
		EXPECT_EQ(scalar_metadata.action_count, bulk_metadata[index].action_count);
		EXPECT_EQ(scalar_metadata.first_page_id, bulk_metadata[index].first_page_id);
		EXPECT_EQ(scalar_metadata.page_count, bulk_metadata[index].page_count);
		EXPECT_EQ(coordinator_metadata[index].bucket_count, bulk_metadata[index].bucket_count);
		EXPECT_EQ(coordinator_metadata[index].action_count, bulk_metadata[index].action_count);
		EXPECT_EQ(coordinator_metadata[index].first_page_id, bulk_metadata[index].first_page_id);
		EXPECT_EQ(coordinator_metadata[index].page_count, bulk_metadata[index].page_count);
		EXPECT_EQ(coordinator_compat_metadata[index].bucket_count, bulk_metadata[index].bucket_count);
		EXPECT_EQ(coordinator_compat_metadata[index].action_count, bulk_metadata[index].action_count);
		EXPECT_EQ(coordinator_compat_metadata[index].first_page_id, bulk_metadata[index].first_page_id);
		EXPECT_EQ(coordinator_compat_metadata[index].page_count, bulk_metadata[index].page_count);
	}
}

TEST_CASE(multiway_external_row_index_validated_append_matches_durable_fallbacks)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	const auto initialize = [](MultiwayExternalRowIndex& index, std::uint64_t& next_page_id) {
		index.append_batch(1U, 0x901U, {
			{ { { 42U }, 0 }, 17U, 2U },
			{ { { 42U }, 2 }, 3U, 1U },
		}, next_page_id);
	};
	const auto second_seat = std::vector<MultiwaySparseRowShape>{
		{ { { 42U }, 1 }, 33U, 1U },
	};
	const auto row_config = [&directory](const std::filesystem::path& path) {
		auto result = config(path);
		result.compaction_fan_in = 4U;
		result.compaction_scratch_bytes = 65536U;
		return result;
	};
	const auto capture = [](const MultiwayExternalRowIndex& index) {
		OrderedRowCapture rows;
		if (!index.visit_ordered_rows(capture_ordered_row, &rows))
			throw std::runtime_error("external row visitor stopped unexpectedly");
		return rows;
	};
	const auto equal_rows = [](const OrderedRowCapture& left, const OrderedRowCapture& right) {
		if (left.state_ids != right.state_ids || left.seats != right.seats || left.rows.size() != right.rows.size())
			return false;
		for (std::size_t index = 0U; index < left.rows.size(); ++index)
		{
			const auto& a = left.rows[index];
			const auto& b = right.rows[index];
			if (a.action_count != b.action_count || a.bucket_count != b.bucket_count ||
				a.first_page_id != b.first_page_id || a.page_count != b.page_count)
				return false;
		}
		return true;
	};

	{
		MultiwayExternalRowIndex legacy(row_config(directory.path() / "valid_legacy"), 16U);
		MultiwayExternalRowIndex reused(row_config(directory.path() / "valid_reused"), 16U);
		std::uint64_t legacy_next = 1U;
		std::uint64_t reused_next = 1U;
		initialize(legacy, legacy_next);
		initialize(reused, reused_next);
		MultiwayExternalRowLookupScratch scratch;
		std::vector<MultiwayExternalRowMetadata> metadata;
		reused.lookup_rows_for_coordinator(second_seat, metadata, scratch);
		EXPECT_EQ(scratch.states().size(), std::size_t{ 1U });
		EXPECT_EQ(scratch.states()[0].seat_mask, 0x05U);
		legacy.append_batch(2U, 0x902U, second_seat, legacy_next);
		reused.append_batch(2U, 0x902U, second_seat, reused_next, scratch);
		EXPECT_EQ(reused_next, legacy_next);
		EXPECT_EQ(reused.next_page_id(), legacy.next_page_id());
		EXPECT_TRUE(equal_rows(capture(reused), capture(legacy)));
	}

	{
		MultiwayExternalRowIndex legacy(row_config(directory.path() / "stale_legacy"), 16U);
		MultiwayExternalRowIndex stale(row_config(directory.path() / "stale_reused"), 16U);
		std::uint64_t legacy_next = 1U;
		std::uint64_t stale_next = 1U;
		initialize(legacy, legacy_next);
		initialize(stale, stale_next);
		MultiwayExternalRowLookupScratch scratch;
		std::vector<MultiwayExternalRowMetadata> metadata;
		stale.lookup_rows_for_coordinator(second_seat, metadata, scratch);
		const std::vector<MultiwaySparseRowShape> unrelated = {
			{ { { 80U }, 0 }, 1U, 1U },
		};
		legacy.append_batch(2U, 0x903U, unrelated, legacy_next);
		stale.append_batch(2U, 0x903U, unrelated, stale_next);
		EXPECT_TRUE(scratch.row_generation() != stale.generation());
		legacy.append_batch(3U, 0x904U, second_seat, legacy_next);
		stale.append_batch(3U, 0x904U, second_seat, stale_next, scratch);
		EXPECT_EQ(stale_next, legacy_next);
		EXPECT_TRUE(equal_rows(capture(stale), capture(legacy)));
	}

	{
		MultiwayExternalRowIndex legacy(row_config(directory.path() / "foreign_legacy"), 16U);
		MultiwayExternalRowIndex target(row_config(directory.path() / "foreign_target"), 16U);
		MultiwayExternalRowIndex foreign(row_config(directory.path() / "foreign_source"), 16U);
		std::uint64_t legacy_next = 1U;
		std::uint64_t target_next = 1U;
		std::uint64_t foreign_next = 1U;
		initialize(legacy, legacy_next);
		initialize(target, target_next);
		initialize(foreign, foreign_next);
		MultiwayExternalRowLookupScratch scratch;
		std::vector<MultiwayExternalRowMetadata> metadata;
		foreign.lookup_rows_for_coordinator(second_seat, metadata, scratch);
		EXPECT_TRUE(scratch.index_identity() != target.instance_identity());
		legacy.append_batch(2U, 0x905U, second_seat, legacy_next);
		target.append_batch(2U, 0x905U, second_seat, target_next, scratch);
		EXPECT_EQ(target_next, legacy_next);
		EXPECT_TRUE(equal_rows(capture(target), capture(legacy)));
	}

	{
		MultiwayExternalRowIndex legacy(row_config(directory.path() / "staged_legacy"), 16U,
			0U, 4096U, true);
		MultiwayExternalRowIndex staged(row_config(directory.path() / "staged_target"), 16U,
			0U, 4096U, true);
		std::uint64_t legacy_next = 1U;
		std::uint64_t staged_next = 1U;
		initialize(legacy, legacy_next);
		initialize(staged, staged_next);
		MultiwayExternalRowLookupScratch scratch;
		std::vector<MultiwayExternalRowMetadata> metadata;
		staged.lookup_rows_for_coordinator(second_seat, metadata, scratch);
		EXPECT_TRUE(scratch.includes_staged());
		legacy.append_batch(2U, 0x906U, second_seat, legacy_next);
		staged.append_batch(2U, 0x906U, second_seat, staged_next, scratch);
		EXPECT_EQ(staged_next, legacy_next);
		EXPECT_TRUE(equal_rows(capture(staged), capture(legacy)));
	}
}

TEST_CASE(multiway_external_row_directory_stages_publishes_and_reconstructs)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	constexpr std::uint64_t directory_budget = 4096U;
	MultiwayExternalRowMetadata metadata{};
	auto row_config = config(directory.path());
	row_config.compaction_fan_in = 8U;
	row_config.compaction_scratch_bytes = 65536U;
	{
		MultiwayExternalRowIndex rows(row_config, 16U, directory_budget,
			directory_budget, true);
		std::uint64_t next_page_id = 1U;
		rows.append_batch(1U, 0x821U, { { { { 700U }, 0 }, 5U, 2U } }, next_page_id);
		EXPECT_THROW(rows.lookup({ 700U }, 0, metadata), std::logic_error);
		EXPECT_TRUE(rows.lookup_for_coordinator({ 700U }, 0, metadata));
		EXPECT_TRUE(!rows.lookup_for_coordinator({ 700U }, 5, metadata));
		rows.publish_staged_directory();
		EXPECT_TRUE(rows.lookup({ 700U }, 0, metadata));
		rows.append_batch(2U, 0x822U, { { { { 700U }, 5 }, 3U, 1U } }, next_page_id);
		EXPECT_THROW(rows.lookup({ 700U }, 0, metadata), std::logic_error);
		EXPECT_TRUE(rows.lookup_for_coordinator({ 700U }, 0, metadata));
		EXPECT_TRUE(rows.lookup_for_coordinator({ 700U }, 5, metadata));
		rows.publish_staged_directory();
		EXPECT_TRUE(rows.lookup({ 700U }, 0, metadata));
		EXPECT_TRUE(rows.lookup({ 700U }, 5, metadata));
		EXPECT_TRUE(!rows.lookup({ 700U }, 4, metadata));
		std::vector<MultiwaySparseRowShape> overflow_rows;
		for (std::uint64_t state_id = 800U; state_id < 825U; ++state_id)
			overflow_rows.push_back({ { { state_id }, 0 }, 1U, 1U });
		rows.append_batch(3U, 0x823U,
			std::vector<MultiwaySparseRowShape>(overflow_rows.begin(), overflow_rows.begin() + 20), next_page_id);
		rows.append_batch(4U, 0x824U,
			std::vector<MultiwaySparseRowShape>(overflow_rows.begin() + 20, overflow_rows.end()), next_page_id);
		EXPECT_TRUE(rows.lookup_for_coordinator({ 800U }, 0, metadata));
		EXPECT_TRUE(rows.lookup_for_coordinator({ 824U }, 0, metadata));
		rows.publish_staged_directory();
		for (std::uint64_t state_id = 800U; state_id < 825U; ++state_id)
			EXPECT_TRUE(rows.lookup({ state_id }, 0, metadata));
	}

	MultiwayExternalRowIndex reopened(row_config, 16U, directory_budget);
	EXPECT_TRUE(reopened.lookup({ 700U }, 0, metadata));
	EXPECT_TRUE(reopened.lookup({ 700U }, 5, metadata));
	EXPECT_TRUE(!reopened.lookup({ 700U }, 4, metadata));
}

TEST_CASE(multiway_external_row_directory_partition_stays_within_fixed_cache_budget)
{
	using namespace texas::solver::multiway;
	constexpr std::uint64_t total_row_index_cache_bytes = 16U * 1024U * 1024U;
	constexpr std::uint64_t resident_budget_bytes = 11U * 1024U * 1024U;
	constexpr std::uint64_t staged_budget_bytes = 3U * 1024U * 1024U;
	const auto capacity = MultiwayExternalRowIndex::directory_capacity_for_budgets(
		resident_budget_bytes, staged_budget_bytes);
	const auto record_cache_bytes = total_row_index_cache_bytes -
		capacity.resident_bytes - capacity.staged_bytes;
	EXPECT_TRUE(capacity.resident_bytes <= resident_budget_bytes);
	EXPECT_TRUE(capacity.staged_bytes <= staged_budget_bytes);
	EXPECT_TRUE(record_cache_bytes >= 512U);
	EXPECT_EQ(capacity.resident_bytes + capacity.staged_bytes + record_cache_bytes,
		total_row_index_cache_bytes);
	const auto tiny_capacity = MultiwayExternalRowIndex::directory_capacity_for_budgets(
		0U, 0U);
	EXPECT_EQ(tiny_capacity.resident_bytes, 0U);
	EXPECT_EQ(tiny_capacity.staged_bytes, 0U);
}

TEST_CASE(multiway_external_compact_pages_batch_capacity_and_abort)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	MultiwayExternalCompactPages pages(page_config, 16U, 32000U);
	EXPECT_TRUE(pages.page_capacity() > 1U);
	EXPECT_TRUE(pages.memory_bytes() <= 32000U);
	pages.begin_batch(1U, 17U);
	for (std::size_t i = 0; i < pages.page_capacity(); ++i)
	{
		const auto id = static_cast<std::uint64_t>(i + 1U);
		auto view = pages.pin(id, { id }, 0, 0U, 1U, 2U);
		pages.mark_dirty(id);
		view.regrets[0] = 123;
		pages.unpin(id);
		EXPECT_EQ(pages.batch_full(), i + 1U == pages.page_capacity());
	}
	pages.abort_batch();
	EXPECT_TRUE(!pages.batch_full());
	auto view = pages.pin(1U, { 1U }, 0, 0U, 1U, 2U);
	EXPECT_EQ(view.regrets[0], 0);
	pages.unpin(1U);
}

TEST_CASE(multiway_external_compact_pages_direct_lookup_index_tracks_eviction)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 48U + 2U * 152U;
	page_config.segment_target_bytes = 2U * 152U;
	EXPECT_THROW(MultiwayExternalCompactPages(page_config, 1U, 16000U, 5000U),
		std::invalid_argument);
	MultiwayExternalCompactPages pages(page_config, 1U, 16000U, 3U);
	EXPECT_EQ(pages.page_capacity(), 2U);
	EXPECT_TRUE(pages.memory_bytes() <= 16000U);

	pages.begin_batch(1U, 17U);
	for (std::uint64_t id : { 1U, 2U })
	{
		auto page = pages.pin(id, { id }, 0, 0U, 1U, 2U);
		pages.mark_dirty(id);
		page.strategy_masses[0] = id * 10U;
		pages.unpin(id);
	}
	pages.commit_batch();

	pages.begin_batch(2U, 19U);
	auto inserted = pages.pin(3U, { 3U }, 0, 0U, 1U, 2U);
	pages.mark_dirty(3U);
	inserted.strategy_masses[0] = 30U;
	pages.unpin(3U);
	pages.commit_batch();

	auto cached = pages.pin(2U, { 2U }, 0, 0U, 1U, 2U);
	EXPECT_EQ(cached.strategy_masses[0], 20U);
	pages.unpin(2U);
	auto reloaded = pages.pin(1U, { 1U }, 0, 0U, 1U, 2U);
	EXPECT_EQ(reloaded.strategy_masses[0], 10U);
	pages.unpin(1U);
	auto still_cached = pages.pin(3U, { 3U }, 0, 0U, 1U, 2U);
	EXPECT_EQ(still_cached.strategy_masses[0], 30U);
	pages.unpin(3U);
	EXPECT_EQ(pages.stats().page_cache_hits, 2U);
	EXPECT_EQ(pages.stats().page_cache_evictions, 2U);
	EXPECT_THROW(pages.pin(4U, { 4U }, 0, 0U, 1U, 2U), std::length_error);
}

TEST_CASE(multiway_external_compact_pages_obey_wal_and_segment_record_limits)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	// A width-one page record has a 144-byte payload and an 8-byte key.
	page_config.maximum_wal_bytes = 48U + 2U * 152U;
	page_config.segment_target_bytes = 2U * 152U;
	MultiwayExternalCompactPages pages(page_config, 1U, 32000U);
	EXPECT_EQ(pages.page_capacity(), 2U);
	pages.begin_batch(1U, 17U);
	for (std::uint64_t id : { 1U, 2U })
	{
		auto page = pages.pin(id, { id }, 0, 0U, 1U, 2U);
		pages.mark_dirty(id);
		page.regrets[0] = static_cast<std::int32_t>(id);
		pages.unpin(id);
	}
	EXPECT_TRUE(pages.batch_full());
	EXPECT_THROW(pages.pin(3U, { 3U }, 0, 0U, 1U, 2U), std::length_error);
	pages.commit_batch();
	EXPECT_EQ(pages.stats().published_records, 2U);
}

TEST_CASE(multiway_external_compact_pages_publish_multiple_pages_and_reopen)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	{
		MultiwayExternalCompactPages pages(page_config, 16U, 32000U);
		pages.begin_batch(1U, 17U);
		for (std::uint64_t id : { 2U, 1U })
		{
			auto view = pages.pin(id, { id }, 0, 0U, 1U, 2U);
			pages.mark_dirty(id);
			view.regrets[0] = static_cast<std::int32_t>(id * 100U);
			pages.unpin(id);
		}
		pages.commit_batch();
		EXPECT_EQ(pages.generation(), 1U);
		const auto stats = pages.stats();
		EXPECT_EQ(stats.run_count, 1U);
		EXPECT_EQ(stats.publications, 1U);
		EXPECT_EQ(stats.published_records, 2U);
		EXPECT_TRUE(stats.manifest_bytes_written > 0U);
	}
	MultiwayExternalCompactPages pages(page_config, 16U, 32000U);
	for (std::uint64_t id : { 1U, 2U })
	{
		auto view = pages.pin(id, { id }, 0, 0U, 1U, 2U);
		EXPECT_EQ(view.regrets[0], static_cast<std::int32_t>(id * 100U));
		pages.unpin(id);
	}
}

TEST_CASE(multiway_external_compact_pages_failed_publication_restores_dirty_pages)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	MultiwayExternalCompactPages pages(page_config, 16U, 32000U);
	pages.begin_batch(1U, 17U);
	auto view = pages.pin(1U, { 1U }, 0, 0U, 1U, 2U);
	pages.mark_dirty(1U);
	view.regrets[0] = 123;
	EXPECT_THROW(pages.commit_batch(), std::logic_error);
	pages.unpin(1U);
	std::ofstream(directory.path() / "CURRENT.tmp", std::ios::binary).put('x');
	EXPECT_THROW(pages.commit_batch(), std::runtime_error);
	view = pages.pin(1U, { 1U }, 0, 0U, 1U, 2U);
	EXPECT_EQ(view.regrets[0], 0);
	pages.unpin(1U);
}

TEST_CASE(multiway_external_compact_pages_commit_reopen_and_rollback)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.cache_bytes = 12000U;
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	{
		MultiwayExternalCompactPages pages(page_config, 16U, page_config.cache_bytes);
		EXPECT_EQ(pages.page_capacity(), 1U);
		EXPECT_TRUE(pages.memory_bytes() <= page_config.cache_bytes);
		pages.begin_batch(1U, 0xabcdefU);
		auto view = pages.pin(1U, { 42U }, 3, 0U, 16U, 4U);
		EXPECT_EQ(view.regrets[2U * view.action_stride + 7U], 0);
		EXPECT_EQ(view.strategy_masses[1U * view.action_stride + 5U], 0U);
		pages.mark_dirty(1U);
		view.regrets[2U * view.action_stride + 7U] = -12345;
		view.strategy_masses[1U * view.action_stride + 5U] = 0xfedcba9876543210ULL;
		pages.unpin(1U);
		pages.commit_batch();
	}
	{
		MultiwayExternalCompactPages pages(page_config, 16U, page_config.cache_bytes);
		auto view = pages.pin(1U, { 42U }, 3, 0U, 16U, 4U);
		EXPECT_EQ(view.regrets[2U * view.action_stride + 7U], -12345);
		EXPECT_EQ(view.strategy_masses[1U * view.action_stride + 5U], 0xfedcba9876543210ULL);
		pages.unpin(1U);
		pages.begin_batch(2U, 0x123456U);
		view = pages.pin(1U, { 42U }, 3, 0U, 16U, 4U);
		pages.mark_dirty(1U);
		view.regrets[2U * view.action_stride + 7U] = 999;
		pages.unpin(1U);
		pages.abort_batch();
		view = pages.pin(1U, { 42U }, 3, 0U, 16U, 4U);
		EXPECT_EQ(view.regrets[2U * view.action_stride + 7U], -12345);
		pages.unpin(1U);
		const auto stats = pages.stats();
		EXPECT_EQ(stats.page_cache_misses, 1U);
		EXPECT_EQ(stats.page_cache_hits, 2U);
	}
}

TEST_CASE(multiway_external_sparse_page_lookup_fixture)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	{
		MultiwayExternalCompactPages pages(page_config, 16U, 32000U);
		for (std::uint64_t generation = 1U; generation <= 24U; ++generation)
		{
			pages.begin_batch(generation, generation);
			for (const auto id : std::array<std::uint64_t, 3U>{ generation * 100U,
					 generation * 100U + 3000U, 6000U })
			{
				auto page = pages.pin(id, { id }, 0, 0U, 1U, 2U);
				pages.mark_dirty(id);
				page.strategy_masses[0] = generation;
				pages.unpin(id);
			}
			pages.commit_batch();
		}
	}
	MultiwayExternalCompactPages pages(page_config, 16U, 12000U);
	const bool filter_enabled = std::getenv("TEXASSOLVER_PB12_FILTER") != nullptr;
	const auto fixture_started = std::chrono::steady_clock::now();
	if (filter_enabled)
		pages.begin_export_filter();
	const auto filter_finished = std::chrono::steady_clock::now();
	MultiwayExternalPageProfile profile;
	for (const auto request : { std::pair<std::uint64_t, std::uint64_t>{ 100U, 1U },
			 std::pair<std::uint64_t, std::uint64_t>{ 6000U, 24U } })
	{
		auto page = pages.pin_profiled(request.first, { request.first }, 0, 0U, 1U, 2U, &profile);
		EXPECT_EQ(page.strategy_masses[0], request.second);
		pages.unpin(request.first);
	}
	std::uint64_t hits = 0U;
	const auto* extended = std::getenv("TEXASSOLVER_PB12_EXTENDED");
	const std::uint64_t request_count = extended != nullptr ? 50000U : 1000U;
	for (std::uint64_t i = 0U; i < request_count; ++i)
	{
		const auto id = 1U + ((i * 7919U) % 5500U);
		auto page = pages.pin_profiled(id, { id }, 0, 0U, 1U, 2U, &profile);
		const auto expected = id % 100U == 0U && id >= 100U && id <= 2400U
			? id / 100U
			: (id % 100U == 0U && id >= 3100U && id <= 5400U
					  ? (id - 3000U) / 100U
					  : 0U);
		EXPECT_EQ(page.strategy_masses[0], expected);
		hits += expected != 0U;
		pages.unpin(id);
	}
	EXPECT_TRUE(profile.record_lookup.index_opens > 0U);
	EXPECT_TRUE(profile.zero_pages > profile.decoded_pages);
	if (filter_enabled)
		EXPECT_TRUE(profile.record_lookup.membership_misses > 0U);
	std::cout << "PB12_SPARSE_PAGE_PROFILE index_opens=" << profile.record_lookup.index_opens
			  << " index_reads=" << profile.record_lookup.index_reads
			  << " range_skips=" << profile.record_lookup.run_range_skips
			  << " membership_misses=" << profile.record_lookup.membership_misses
			  << " filter_build_ns=" << std::chrono::duration_cast<std::chrono::nanoseconds>(filter_finished - fixture_started).count()
			  << " data_reads=" << profile.record_lookup.data_reads
			  << " zero_pages=" << profile.zero_pages << " hits=" << hits << '\n';
	if (filter_enabled)
		pages.end_export_filter();
}

TEST_CASE(multiway_external_export_filter_rejects_corruption_and_allows_retry)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 1U, { { 4U, { 4U, 10U } }, { 8U, { 8U, 20U } } });
	std::filesystem::resize_file(directory.path() / "run_1.idx", 0U);
	EXPECT_THROW(store.begin_export_filter(), std::invalid_argument);
	EXPECT_THROW(store.begin_export_filter(), std::invalid_argument);
}

TEST_CASE(multiway_external_export_filter_preserves_lookup_and_blocks_mutation)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 2U);
	store.append_batch(1U, 1U, { { 4U, { 4U, 10U } }, { 8U, { 8U, 10U } } });
	store.append_batch(2U, 2U, { { 4U, { 4U, 20U } }, { 9U, { 9U, 20U } } });
	store.begin_export_filter();
	MultiwayExternalRecordLookupProfile profile;
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup_profiled(4U, payload, profile));
	EXPECT_EQ(payload[1], 20U);
	EXPECT_TRUE(store.lookup_profiled(8U, payload, profile));
	EXPECT_EQ(payload[1], 10U);
	EXPECT_TRUE(!store.lookup_profiled(7U, payload, profile));
	EXPECT_EQ(profile.membership_misses, 1U);
	EXPECT_THROW(store.append_batch(3U, 3U, { { 7U, { 7U, 30U } } }), std::logic_error);
	EXPECT_THROW(store.compact(), std::logic_error);
	store.end_export_filter();
	store.append_batch(3U, 3U, { { 7U, { 7U, 30U } } });
	EXPECT_TRUE(store.lookup(7U, payload));
	EXPECT_EQ(payload[1], 30U);
}

TEST_CASE(multiway_external_compact_pages_match_reference_cell_encoding)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.cache_bytes = 12000U;
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	const MultiwaySparseRowShape shape{ { { 42U }, 3 }, 16U, 4U };
	MultiwayCompactStorage reference(1U, 64U, 16U);
	reference.admit_row(shape);
	MultiwayExternalCompactPages external(page_config, 16U, page_config.cache_bytes);
	external.begin_batch(1U, 0xabcU);
	auto page = external.pin(1U, { 42U }, 3, 0U, 16U, 4U);
	const auto* row = reference.metadata(shape.infoset);
	const std::array<std::array<double, 2U>, 4U> deltas = { { { { -1.25, 0.5 } }, { { 2.0, 3.25 } }, { { -0.75, 1.0 } }, { { 4.5, 2.0 } } } };
	for (std::uint8_t action = 0U; action < shape.action_count; ++action)
	{
		reference.apply_delta(*row, 7U, action, deltas[action][0], deltas[action][1]);
		const auto cell = static_cast<std::size_t>(action) * page.action_stride + 7U;
		page.regrets[cell] = static_cast<std::int32_t>(page.regrets[cell] + deltas[action][0] * 1024.0);
		page.strategy_masses[cell] += static_cast<std::uint64_t>(deltas[action][1] * MultiwayCompactStorage::kMassScale);
	}
	external.mark_dirty(1U);
	external.unpin(1U);
	external.commit_batch();
	const auto reference_page = reference.checkpoint_page(0U);
	auto persisted = external.pin(1U, { 42U }, 3, 0U, 16U, 4U);
	for (std::uint8_t action = 0U; action < shape.action_count; ++action)
	{
		const auto cell = static_cast<std::size_t>(action) * persisted.action_stride + 7U;
		EXPECT_EQ(persisted.regrets[cell], reference_page.regrets[cell]);
		EXPECT_EQ(persisted.strategy_masses[cell], reference_page.strategy_masses[cell]);
	}
	external.unpin(1U);
}

TEST_CASE(multiway_external_compact_storage_matches_reference_batch_arithmetic)
{
	using namespace texas::solver::multiway;
	static_assert(!std::is_copy_constructible<MultiwayExternalCompactStorage::PinnedBucket>::value,
		"pinned external bucket handles must not duplicate cache pins");
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	const auto row_config = config(directory.path() / "rows");
	const MultiwaySparseRowShape shape{ { { 42U }, 3 }, 17U, 3U };
	MultiwayCompactStorage reference(1U, 51U, 16U);
	reference.admit_row(shape);
	MultiwayExternalCompactStorage external(row_config, page_config, 16U, 16000U);
	external.admit_rows(1U, 0xabcU, { shape });
	MultiwayExternalRowBinding binding{};
	EXPECT_TRUE(external.lookup_row(shape.infoset, binding));
	external.begin_batch(1U, 0xabcU);
	const std::array<MultiwayWorkerDelta, 6U> deltas = { {
		{ shape.infoset, 0U, 0U, -2.5, 1.25, 0U },
		{ shape.infoset, 0U, 1U, 3.0, 4.5, 1U },
		{ shape.infoset, 15U, 1U, -0.75, 2.0, 2U },
		{ shape.infoset, 16U, 2U, 1'900'000.0, 1'099'511'627'776.0, 3U },
		{ shape.infoset, 16U, 2U, 200'000.0, 1'099'511'627'776.0, 4U },
		{ shape.infoset, 16U, 0U, -2'500'000.0, 0.0, 5U },
	} };
	std::size_t delta_index = 0U;
	while (delta_index < deltas.size())
	{
		auto pinned = external.pin_bucket(binding, deltas[delta_index].bucket, true);
		const auto bucket = deltas[delta_index].bucket;
		while (delta_index < deltas.size() && deltas[delta_index].bucket == bucket)
		{
			const auto& delta = deltas[delta_index++];
			reference.apply_delta(delta.infoset, delta.bucket, delta.action, delta.regret, delta.strategy_sum);
			external.apply_delta(pinned, delta.action, delta.regret, delta.strategy_sum);
		}
		external.unpin_bucket(pinned);
	}
	external.commit_batch();
	for (const auto bucket : { 0U, 15U, 16U })
	{
		std::array<double, 3U> expected_regret{};
		std::array<double, 3U> actual_regret{};
		std::array<double, 3U> expected_average{};
		std::array<double, 3U> actual_average{};
		reference.regret_matched_strategy_into(shape.infoset, bucket,
			expected_regret.data(), expected_regret.size());
		reference.average_strategy_into(shape.infoset, bucket,
			expected_average.data(), expected_average.size());
		external.regret_matched_strategy_into(binding, bucket,
			actual_regret.data(), actual_regret.size());
		external.average_strategy_into(binding, bucket,
			actual_average.data(), actual_average.size());
		for (std::size_t action = 0U; action < expected_regret.size(); ++action)
		{
			EXPECT_EQ(actual_regret[action], expected_regret[action]);
			EXPECT_EQ(actual_average[action], expected_average[action]);
		}
	}
	EXPECT_EQ(external.action_below_regret(binding, 16U, 2U, 0.0),
		reference.action_below_regret(shape.infoset, 16U, 2U, 0.0));
	external.compact();
	MultiwayExternalCompactStorage reopened(row_config, page_config, 16U, 16000U);
	MultiwayExternalRowBinding reopened_binding{};
	EXPECT_TRUE(reopened.lookup_row(shape.infoset, reopened_binding));
	std::array<double, 3U> reopened_policy{};
	reopened.regret_matched_strategy_into(reopened_binding, 16U,
		reopened_policy.data(), reopened_policy.size());
	std::array<double, 3U> expected_policy{};
	reference.regret_matched_strategy_into(shape.infoset, 16U,
		expected_policy.data(), expected_policy.size());
	for (std::size_t action = 0U; action < expected_policy.size(); ++action)
		EXPECT_EQ(reopened_policy[action], expected_policy[action]);
	auto reopened_pinned = reopened.pin_bucket(reopened_binding, 16U, false);
	std::array<double, 3U> pinned_policy{};
	reopened.regret_matched_strategy_into(reopened_pinned,
		pinned_policy.data(), pinned_policy.size());
	for (std::size_t action = 0U; action < expected_policy.size(); ++action)
		EXPECT_EQ(pinned_policy[action], expected_policy[action]);
	EXPECT_EQ(reopened.action_below_regret(reopened_pinned, 2U, 0.0),
		reference.action_below_regret(shape.infoset, 16U, 2U, 0.0));
	std::array<bool, 3U> pinned_thresholds{};
	for (std::uint8_t action = 0U; action < pinned_thresholds.size(); ++action)
		pinned_thresholds[action] = reopened.action_below_regret(reopened_pinned, action, 0.0);
	for (std::uint8_t action = 0U; action < pinned_thresholds.size(); ++action)
		EXPECT_EQ(pinned_thresholds[action], reference.action_below_regret(shape.infoset, 16U, action, 0.0));
	bool read_only_update_rejected = false;
	try
	{
		reopened.apply_delta(reopened_pinned, 2U, 1.0, 0.0);
	}
	catch (const std::invalid_argument&)
	{
		read_only_update_rejected = true;
	}
	EXPECT_TRUE(read_only_update_rejected);
	reopened.unpin_bucket(reopened_pinned);
	bool foreign_binding_rejected = false;
	try
	{
		external.regret_matched_strategy_into(reopened_binding, 16U,
			reopened_policy.data(), reopened_policy.size());
	}
	catch (const std::invalid_argument&)
	{
		foreign_binding_rejected = true;
	}
	EXPECT_TRUE(foreign_binding_rejected);
}

TEST_CASE(multiway_external_row_binding_rejects_reconstructed_owner_at_same_address)
{
	using namespace texas::solver::multiway;
	using Storage = MultiwayExternalCompactStorage;
	TestDirectory directory;
	auto row_config = config(directory.path() / "rows");
	auto page_config = config(directory.path() / "pages");
	const MultiwaySparseRowShape shape{ { { 42U }, 3 }, 17U, 3U };
	using StorageBuffer = std::aligned_storage_t<sizeof(Storage), alignof(Storage)>;
	StorageBuffer buffer;
	auto* first = new (&buffer) Storage(row_config, page_config, 16U, 16000U);
	first->admit_rows(1U, 0xabcU, { shape });
	MultiwayExternalRowBinding stale_binding{};
	EXPECT_TRUE(first->lookup_row(shape.infoset, stale_binding));
	first->~Storage();

	auto* reconstructed = new (&buffer) Storage(row_config, page_config, 16U, 16000U);
	std::array<double, 3U> strategy{};
	EXPECT_THROW(reconstructed->regret_matched_strategy_into(
		stale_binding, 0U, strategy.data(), strategy.size()), std::out_of_range);
	reconstructed->~Storage();
}

TEST_CASE(multiway_external_pinned_page_average_matches_bucket_order)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	const auto row_config = config(directory.path() / "rows");
	constexpr std::uint32_t bucket_count = 18U;
	constexpr std::uint32_t page_width = 16U;
	constexpr std::uint8_t action_count = 3U;
	const MultiwaySparseRowShape shape{ { { 42U }, 3 }, bucket_count, action_count };
	MultiwayCompactStorage reference(1U, 54U, page_width);
	reference.admit_row(shape);
	MultiwayExternalCompactStorage external(row_config, page_config, page_width, 16000U);
	external.admit_rows(1U, 0xdefU, { shape });
	MultiwayExternalRowBinding binding{};
	EXPECT_TRUE(external.lookup_row(shape.infoset, binding));
	external.begin_batch(1U, 0xdefU);
	for (std::uint32_t bucket = 0U; bucket < bucket_count; ++bucket)
	{
		// Leave one bucket in each page at zero mass to cover uniform fallback.
		if (bucket == 0U || bucket == page_width)
			continue;
		for (std::uint8_t action = 0U; action < action_count; ++action)
		{
			const auto strategy_sum = static_cast<double>((bucket + 1U) * (action + 1U));
			reference.apply_delta(shape.infoset, bucket, action, 0.0, strategy_sum);
			external.apply_delta(binding, bucket, action, 0.0, strategy_sum);
		}
	}
	external.commit_batch();

	std::array<double, action_count> expected{};
	std::array<double, action_count> direct{};
	std::array<double, action_count> reused_page{};
	std::uint32_t next_bucket = 0U;
	std::uint32_t page_count = 0U;
	for (std::uint32_t first_bucket = 0U; first_bucket < bucket_count;)
	{
		auto pinned = external.pin_bucket(binding, first_bucket, false);
		try
		{
			const auto buckets_in_page = pinned.page.bucket_count;
			EXPECT_EQ(pinned.local_bucket, 0U);
			if (buckets_in_page == 0U || buckets_in_page > bucket_count - first_bucket)
				throw std::runtime_error("pinned external page has an invalid bucket range");
			for (std::uint32_t local_bucket = 0U; local_bucket < buckets_in_page; ++local_bucket)
			{
				const auto bucket = first_bucket + local_bucket;
				EXPECT_EQ(bucket, next_bucket);
				pinned.local_bucket = local_bucket;
				reference.average_strategy_into(shape.infoset, bucket,
					expected.data(), expected.size());
				external.average_strategy_into(binding, bucket, direct.data(), direct.size());
				external.average_strategy_into(pinned, reused_page.data(), reused_page.size());
				for (std::size_t action = 0U; action < action_count; ++action)
				{
					EXPECT_EQ(direct[action], expected[action]);
					EXPECT_EQ(reused_page[action], direct[action]);
				}
				++next_bucket;
			}
			first_bucket += buckets_in_page;
			++page_count;
		}
		catch (...)
		{
			external.unpin_bucket(pinned);
			throw;
		}
		external.unpin_bucket(pinned);
	}
	EXPECT_EQ(next_bucket, bucket_count);
	EXPECT_EQ(page_count, 2U);
}

TEST_CASE(multiway_external_page_profile_distinguishes_absent_cached_and_reopened_pages)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	const auto row_config = config(directory.path() / "rows");
	const MultiwaySparseRowShape shape{ { { 51U }, 0 }, 1U, 2U };
	{
		MultiwayExternalCompactStorage storage(row_config, page_config, 16U, 16000U);
		storage.admit_rows(1U, 0x123U, { shape });
		MultiwayExternalRowBinding binding;
		EXPECT_TRUE(storage.lookup_row(shape.infoset, binding));
		MultiwayExternalPageProfile profile;
		auto first = storage.pin_bucket_profiled(binding, 0U, false, &profile);
		std::array<double, 2U> average{};
		storage.average_strategy_into(first, average.data(), average.size());
		EXPECT_EQ(average[0], 0.5);
		EXPECT_EQ(average[1], 0.5);
		storage.unpin_bucket(first);
		EXPECT_EQ(profile.zero_pages, 1U);
		EXPECT_EQ(profile.decoded_pages, 0U);
		auto cached = storage.pin_bucket_profiled(binding, 0U, false, &profile);
		storage.unpin_bucket(cached);
		EXPECT_EQ(profile.zero_pages, 1U);
		storage.begin_batch(1U, 0x123U);
		storage.apply_delta(binding, 0U, 0U, 0.0, 1.0);
		storage.commit_batch();
	}
	{
		MultiwayExternalCompactStorage reopened(row_config, page_config, 16U, 16000U);
		MultiwayExternalRowBinding binding;
		EXPECT_TRUE(reopened.lookup_row(shape.infoset, binding));
		MultiwayExternalPageProfile profile;
		auto page = reopened.pin_bucket_profiled(binding, 0U, false, &profile);
		std::array<double, 2U> average{};
		reopened.average_strategy_into(page, average.data(), average.size());
		reopened.unpin_bucket(page);
		EXPECT_EQ(profile.decoded_pages, 1U);
		EXPECT_EQ(profile.zero_pages, 0U);
		EXPECT_EQ(profile.record_lookup.index_opens, 1U);
		EXPECT_EQ(profile.record_lookup.index_reads, 2U);
		EXPECT_EQ(profile.record_lookup.data_opens, 1U);
		EXPECT_EQ(profile.record_lookup.data_reads, 1U);
		EXPECT_TRUE(profile.record_lookup.requested_bytes > 16U);
		EXPECT_EQ(average[0], 1.0);
		EXPECT_EQ(average[1], 0.0);
		EXPECT_THROW(reopened.pin_bucket_profiled(binding, 1U, false, &profile), std::out_of_range);
		EXPECT_THROW(reopened.pin_bucket_profiled(binding, 0U, true, &profile), std::logic_error);
		// Compaction requires every page to be unpinned and clean.
		reopened.compact();
	}
}

TEST_CASE(multiway_external_profiled_page_rejects_wrong_cached_identity)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	MultiwayExternalCompactPages pages(page_config, 16U, 16000U);
	MultiwayExternalPageProfile profile;
	auto first = pages.pin_profiled(1U, { 51U }, 0, 0U, 1U, 2U, &profile);
	pages.unpin(first.page_id);
	EXPECT_THROW(pages.pin_profiled(1U, { 52U }, 0, 0U, 1U, 2U, &profile), std::invalid_argument);
	EXPECT_EQ(profile.zero_pages, 1U);
	EXPECT_EQ(profile.decoded_pages, 0U);
	auto again = pages.pin_profiled(1U, { 51U }, 0, 0U, 1U, 2U, &profile);
	pages.unpin(again.page_id);
	pages.compact();
}

TEST_CASE(multiway_external_profiled_pin_rejects_corrupt_page_without_leaking_pin)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	const auto row_config = config(directory.path() / "rows");
	const MultiwaySparseRowShape shape{ { { 52U }, 0 }, 1U, 2U };
	{
		MultiwayExternalCompactStorage storage(row_config, page_config, 16U, 16000U);
		storage.admit_rows(1U, 0x124U, { shape });
		MultiwayExternalRowBinding binding;
		EXPECT_TRUE(storage.lookup_row(shape.infoset, binding));
		storage.begin_batch(1U, 0x124U);
		storage.apply_delta(binding, 0U, 0U, 0.0, 1.0);
		storage.commit_batch();
	}
	{
		MultiwayExternalCompactStorage reopened(row_config, page_config, 16U, 16000U);
		MultiwayExternalRowBinding binding;
		EXPECT_TRUE(reopened.lookup_row(shape.infoset, binding));
		std::fstream file(directory.path() / "pages" / "run_1.dat",
			std::ios::binary | std::ios::in | std::ios::out);
		EXPECT_TRUE(static_cast<bool>(file));
		file.seekg(16);
		char byte = 0;
		file.read(&byte, 1);
		EXPECT_TRUE(static_cast<bool>(file));
		byte ^= 1;
		file.seekp(16);
		file.write(&byte, 1);
		file.close();
		EXPECT_TRUE(static_cast<bool>(file));
		MultiwayExternalPageProfile profile;
		EXPECT_THROW(reopened.pin_bucket_profiled(binding, 0U, false, &profile), std::invalid_argument);
		EXPECT_THROW(reopened.pin_bucket_profiled(binding, 0U, false, &profile), std::invalid_argument);
		EXPECT_EQ(profile.zero_pages, 0U);
		EXPECT_EQ(profile.decoded_pages, 0U);
		EXPECT_EQ(profile.record_lookup.data_reads, 1U);
		reopened.compact();
	}
}

TEST_CASE(multiway_external_record_store_compacts_deterministically)
{
	using namespace texas::solver::multiway;
	TestDirectory left_directory;
	TestDirectory right_directory;
	for (const auto& path : { left_directory.path(), right_directory.path() })
	{
		MultiwayExternalRecordStore store(config(path), 4U);
		store.append_batch(1U, 1U, records(1U));
		store.append_batch(2U, 2U, records(8U));
		store.compact();
		EXPECT_EQ(store.record_count(), 4U);
		EXPECT_EQ(store.generation(), 3U);
		const auto stats = store.stats();
		EXPECT_EQ(stats.run_count, 1U);
		EXPECT_EQ(stats.compactions, 1U);
		EXPECT_TRUE(stats.compaction_read_bytes > 0U);
		EXPECT_TRUE(stats.compaction_written_bytes > 0U);
	}
	const auto left = std::filesystem::file_size(left_directory.path() / "run_3.dat");
	const auto right = std::filesystem::file_size(right_directory.path() / "run_3.dat");
	EXPECT_EQ(left, right);
	std::ifstream left_data(left_directory.path() / "run_3.dat", std::ios::binary);
	std::ifstream right_data(right_directory.path() / "run_3.dat", std::ios::binary);
	std::array<char, 128U> left_bytes{};
	std::array<char, 128U> right_bytes{};
	left_data.read(left_bytes.data(), left_bytes.size());
	right_data.read(right_bytes.data(), right_bytes.size());
	EXPECT_EQ(left_data.gcount(), right_data.gcount());
	EXPECT_TRUE(std::equal(left_bytes.begin(), left_bytes.begin() + left_data.gcount(), right_bytes.begin()));
}

TEST_CASE(multiway_external_compaction_reduces_only_one_bounded_fan_in)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	for (std::uint64_t batch = 1U; batch <= 5U; ++batch)
		store.append_batch(batch, batch, records(batch * 10U));
	EXPECT_EQ(store.stats().run_count, 5U);
	store.compact();
	EXPECT_EQ(store.stats().run_count, 4U);
	EXPECT_EQ(store.stats().compactions, 1U);
}

TEST_CASE(multiway_external_record_store_fails_closed_after_compaction_read_failure)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	store.append_batch(1U, 1U, records(1U));
	store.append_batch(2U, 2U, records(8U));
	std::filesystem::remove(directory.path() / "run_1.dat");
	bool compaction_failed = false;
	try
	{
		store.compact();
	}
	catch (const std::runtime_error&)
	{
		compaction_failed = true;
	}
	EXPECT_TRUE(compaction_failed);
	std::vector<std::uint8_t> payload;
	bool later_lookup_failed_closed = false;
	try
	{
		static_cast<void>(store.lookup(1U, payload));
	}
	catch (const std::runtime_error&)
	{
		later_lookup_failed_closed = true;
	}
	EXPECT_TRUE(later_lookup_failed_closed);
}

TEST_CASE(multiway_external_compaction_can_retain_previous_runs_until_commit)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	{
		MultiwayExternalRecordStore store(config(directory.path()), 4U);
		store.append_batch(1U, 1U, records(1U));
		store.append_batch(2U, 2U, records(8U));
		store.compact(true);
		EXPECT_EQ(store.generation(), 3U);
		EXPECT_TRUE(std::filesystem::exists(directory.path() / "run_1.dat"));
		EXPECT_TRUE(std::filesystem::exists(directory.path() / "run_2.dat"));
		EXPECT_TRUE(std::filesystem::exists(directory.path() / "run_3.dat"));
	}
	{
		MultiwayExternalRecordStore reopened(config(directory.path()), 4U);
		EXPECT_EQ(reopened.record_count(), 4U);
		EXPECT_TRUE(!std::filesystem::exists(directory.path() / "run_1.dat"));
		EXPECT_TRUE(!std::filesystem::exists(directory.path() / "run_2.dat"));
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(reopened.lookup(10U, payload));
	}
}

TEST_CASE(multiway_external_record_store_compaction_keeps_newest_page_version)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	store.append_batch(1U, 1U, records(10U));
	store.append_batch(2U, 2U, { { 10U, { 0xeeU, 0U, 0U, 0U } }, { 30U, { 0x30U, 0U, 0U, 0U } } });
	EXPECT_EQ(store.record_count(), 4U);
	store.compact();
	EXPECT_EQ(store.record_count(), 3U);
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(store.lookup(10U, payload));
	EXPECT_EQ(payload[0], 0xeeU);
	MultiwayExternalRecordStore reopened(config(directory.path()), 4U);
	EXPECT_TRUE(reopened.lookup(10U, payload));
	EXPECT_EQ(payload[0], 0xeeU);
}

TEST_CASE(multiway_external_record_store_compaction_reads_sorted_runs_sequentially)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto storage_config = config(directory.path());
	MultiwayExternalRecordStore store(storage_config, 4U);
	store.append_batch(1U, 1U, { { 5U, { 0x05U, 0U, 0U, 0U } } });
	store.append_batch(2U, 2U, {
								   { 10U, { 0x10U, 0U, 0U, 0U } },
								   { 20U, { 0x20U, 0U, 0U, 0U } },
								   { 30U, { 0x30U, 0U, 0U, 0U } },
							   });
	store.append_batch(3U, 3U, {
								   { 10U, { 0xaaU, 0U, 0U, 0U } },
								   { 25U, { 0x25U, 0U, 0U, 0U } },
								   { 30U, { 0xbbU, 0U, 0U, 0U } },
								   { 40U, { 0x40U, 0U, 0U, 0U } },
							   });

	store.compact();
	const std::vector<std::uint64_t> expected_keys{ 5U, 10U, 20U, 25U, 30U, 40U };
	OrderedRecordCapture compacted;
	EXPECT_TRUE(store.visit_ordered_records(capture_ordered_record, &compacted));
	EXPECT_EQ(compacted.keys, expected_keys);
	EXPECT_EQ(compacted.payloads[1][0], 0xaaU);
	EXPECT_EQ(compacted.payloads[4][0], 0xbbU);

	MultiwayExternalRecordStore reopened(storage_config, 4U);
	std::vector<std::uint8_t> payload;
	EXPECT_TRUE(reopened.lookup(30U, payload));
	EXPECT_EQ(payload[0], 0xbbU);
	EXPECT_TRUE(reopened.lookup(40U, payload));
	EXPECT_EQ(payload[0], 0x40U);
}

TEST_CASE(multiway_external_page_cache_pins_bounds_commits_and_rolls_back_pages)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 16U);
	MultiwayExternalPageCache cache(store, 8192U);
	EXPECT_TRUE(cache.page_capacity() > 0U);
	cache.begin_batch(1U, 77U);
	auto page = cache.pin(101U);
	EXPECT_EQ(page.size, 16U);
	cache.mark_dirty(page.key);
	page.bytes[0] = 0x33U;
	page.bytes[15] = 0x44U;
	cache.unpin(page.key);
	EXPECT_EQ(cache.dirty_page_count(), 1U);
	cache.commit_batch();
	MultiwayExternalPageCache restored(store, 8192U);
	const auto restored_page = restored.pin(101U);
	EXPECT_EQ(restored_page.bytes[0], 0x33U);
	EXPECT_EQ(restored_page.bytes[15], 0x44U);
	restored.unpin(restored_page.key);

	cache.begin_batch(2U, 88U);
	page = cache.pin(101U);
	cache.mark_dirty(page.key);
	page.bytes[0] = 0x99U;
	cache.unpin(page.key);
	cache.abort_batch();
	page = cache.pin(101U);
	EXPECT_EQ(page.bytes[0], 0x33U);
	cache.unpin(page.key);
}

TEST_CASE(multiway_external_page_cache_does_not_evict_pinned_or_dirty_pages)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 16U);
	MultiwayExternalPageCache cache(store, 4096U);
	std::vector<MultiwayExternalPageCache::PageView> pinned;
	pinned.reserve(cache.page_capacity());
	for (std::size_t index = 0U; index < cache.page_capacity(); ++index)
		pinned.push_back(cache.pin(index + 1U));
	EXPECT_THROW(cache.pin(cache.page_capacity() + 1U), std::length_error);
	for (const auto page : pinned)
		cache.unpin(page.key);
	cache.begin_batch(1U, 1U);
	for (const auto page : pinned)
	{
		const auto dirty = cache.pin(page.key);
		cache.mark_dirty(dirty.key);
		cache.unpin(dirty.key);
	}
	EXPECT_THROW(cache.pin(cache.page_capacity() + 1U), std::length_error);
	cache.abort_batch();
	EXPECT_EQ(cache.pin(cache.page_capacity() + 1U).key, cache.page_capacity() + 1U);
}

TEST_CASE(multiway_external_read_epoch_reuses_verified_bucket_view_and_blocks_mutation)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	auto row_config = config(directory.path() / "rows");
	row_config.maximum_wal_bytes = 65536U;
	row_config.segment_target_bytes = 65536U;
	const MultiwaySparseRowShape shape{ { { 42U }, 3 }, 17U, 3U };
	std::vector<MultiwaySparseRowShape> row_shapes{ shape };
	for (std::uint64_t state_id = 100U; state_id < 180U; ++state_id)
		row_shapes.push_back({ { { state_id }, 3 }, 17U, 3U });
	MultiwayCompactStorage reference(1U, 51U, 16U);
	reference.admit_row(shape);
	MultiwayExternalCompactStorage external(row_config, page_config, 16U, 16000U);
	external.admit_rows(1U, 0xabcU, row_shapes);
	MultiwayExternalRowBinding binding{};
	EXPECT_TRUE(external.lookup_row(shape.infoset, binding));
	external.begin_batch(1U, 0xabcU);
	for (std::uint32_t bucket : { 0U, 16U })
	{
		for (std::uint8_t action = 0U; action < shape.action_count; ++action)
		{
			const auto regret = static_cast<double>((bucket + 1U) * (action + 2U));
			external.apply_delta(binding, bucket, action, regret, regret + 3.0);
			reference.apply_delta(shape.infoset, bucket, action, regret, regret + 3.0);
		}
	}
	external.commit_batch();
	EXPECT_THROW(([&]() {
		auto failed_epoch = external.begin_read_epoch();
		throw std::runtime_error("cancel read epoch scope");
	}()), std::runtime_error);
	for (std::size_t index = 1U; index < row_shapes.size(); ++index)
	{
		MultiwayExternalRowBinding spare_binding{};
		EXPECT_TRUE(external.lookup_row(row_shapes[index].infoset, spare_binding));
		auto spare_page = external.pin_bucket(spare_binding, 0U, false);
		external.unpin_bucket(spare_page);
	}
	auto resident_page = external.pin_bucket(binding, 0U, false);
	external.unpin_bucket(resident_page);

	auto first_epoch = external.begin_read_epoch();
	auto second_epoch = external.begin_read_epoch();
	EXPECT_THROW(external.pin_bucket(binding, 0U, false), std::logic_error);
	EXPECT_THROW(external.admit_rows(2U, 0xdefU, { shape }), std::logic_error);
	EXPECT_THROW(external.compact(), std::logic_error);
	std::array<std::int32_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> first_regret_scratch{};
	std::array<std::uint64_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> first_mass_scratch{};
	std::array<std::int32_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> regret_scratch{};
	std::array<std::uint64_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> mass_scratch{};
	auto first_page = external.pin_read_bucket(binding, 0U,
		first_epoch, first_regret_scratch.data(), first_mass_scratch.data());
	auto second_page = external.pin_read_bucket(binding, 16U,
		second_epoch, regret_scratch.data(), mass_scratch.data());
	EXPECT_TRUE(first_page.page.regrets != first_regret_scratch.data());
	EXPECT_TRUE(second_page.page.regrets == regret_scratch.data());
	std::array<double, 3U> expected_strategy{};
	std::array<double, 3U> actual_strategy{};
	std::array<bool, 3U> expected_below{};
	std::array<bool, 3U> actual_below{};
	reference.regret_matched_strategy_into(shape.infoset, 16U,
		expected_strategy.data(), expected_strategy.size());
	external.regret_matched_strategy_into(second_page,
		actual_strategy.data(), actual_strategy.size());
	for (std::size_t action = 0U; action < expected_strategy.size(); ++action)
	{
		EXPECT_EQ(actual_strategy[action], expected_strategy[action]);
		expected_below[action] = reference.action_below_regret(
			shape.infoset, 16U, static_cast<std::uint8_t>(action), 2.0);
		actual_below[action] = external.action_below_regret(
			second_page, static_cast<std::uint8_t>(action), 2.0);
		EXPECT_EQ(actual_below[action], expected_below[action]);
	}
	std::array<double, 3U> first_expected_strategy{};
	std::array<double, 3U> first_actual_strategy{};
	reference.regret_matched_strategy_into(shape.infoset, 0U,
		first_expected_strategy.data(), first_expected_strategy.size());
	external.regret_matched_strategy_into(first_page,
		first_actual_strategy.data(), first_actual_strategy.size());
	for (std::size_t action = 0U; action < first_expected_strategy.size(); ++action)
		EXPECT_EQ(first_actual_strategy[action], first_expected_strategy[action]);
	external.unpin_bucket(second_page);
	external.unpin_bucket(first_page);
	EXPECT_THROW(external.begin_batch(2U, 0xdefU), std::logic_error);
	first_epoch.reset();
	EXPECT_THROW(external.begin_batch(2U, 0xdefU), std::logic_error);
	second_epoch.reset();
	external.begin_batch(2U, 0xdefU);
	external.apply_delta(binding, 0U, 0U, 1000.0, 2000.0);
	external.abort_batch();
	std::array<double, 3U> after_abort{};
	std::array<double, 3U> expected_after_abort{};
	reference.regret_matched_strategy_into(shape.infoset, 0U,
		expected_after_abort.data(), expected_after_abort.size());
	external.regret_matched_strategy_into(binding, 0U,
		after_abort.data(), after_abort.size());
	for (std::size_t action = 0U; action < after_abort.size(); ++action)
		EXPECT_EQ(after_abort[action], expected_after_abort[action]);
	const MultiwaySparseRowShape invalid_shape{ { { 999U }, 3 }, 1U, 0U };
	EXPECT_THROW(external.admit_rows(2U, 0xdefU, { invalid_shape }), std::invalid_argument);
	auto after_failed_mutation = external.begin_read_epoch();
	after_failed_mutation.reset();
	auto after_abort_epoch = external.begin_read_epoch();
	after_abort_epoch.reset();
}

TEST_CASE(multiway_external_read_epoch_fallback_rejects_wrong_page_identity)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	{
		MultiwayExternalCompactPages pages(page_config, 16U, 16000U);
		pages.begin_batch(1U, 0x456U);
		auto page = pages.pin(1U, { 52U }, 0, 0U, 1U, 2U);
		pages.mark_dirty(page.page_id);
		page.regrets[0U] = 9;
		page.strategy_masses[0U] = 17U;
		pages.unpin(page.page_id);
		pages.commit_batch();
	}
	MultiwayExternalCompactPages reopened(page_config, 16U, 16000U);
	auto epoch = reopened.begin_read_epoch();
	std::array<std::int32_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> regret_scratch{};
	std::array<std::uint64_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> mass_scratch{};
	EXPECT_THROW(reopened.pin_read(1U, { 53U }, 0, 0U, 1U, 2U, 0U,
		epoch, regret_scratch.data(), mass_scratch.data()), std::invalid_argument);
	EXPECT_THROW(reopened.pin_read(1U, { 52U }, 1, 0U, 1U, 2U, 0U,
		epoch, regret_scratch.data(), mass_scratch.data()), std::invalid_argument);
	EXPECT_THROW(reopened.pin_read(1U, { 52U }, 0, 1U, 1U, 2U, 0U,
		epoch, regret_scratch.data(), mass_scratch.data()), std::invalid_argument);
	const auto page = reopened.pin_read(1U, { 52U }, 0, 0U, 1U, 2U, 0U,
		epoch, regret_scratch.data(), mass_scratch.data());
	EXPECT_EQ(page.regrets[0U], 9);
	EXPECT_EQ(page.strategy_masses[0U], 17U);
}

TEST_CASE(multiway_external_read_epoch_fallback_rejects_corrupt_page_checksum)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path() / "pages");
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	{
		MultiwayExternalCompactPages pages(page_config, 16U, 16000U);
		pages.begin_batch(1U, 0x789U);
		auto page = pages.pin(1U, { 54U }, 1, 0U, 1U, 2U);
		pages.mark_dirty(page.page_id);
		page.regrets[0U] = -5;
		pages.unpin(page.page_id);
		pages.commit_batch();
	}
	MultiwayExternalCompactPages reopened(page_config, 16U, 16000U);
	{
		std::fstream file(directory.path() / "pages" / "run_1.dat",
			std::ios::binary | std::ios::in | std::ios::out);
		EXPECT_TRUE(static_cast<bool>(file));
		file.seekg(16);
		char byte = 0;
		file.read(&byte, 1);
		EXPECT_TRUE(static_cast<bool>(file));
		byte ^= 1;
		file.seekp(16);
		file.write(&byte, 1);
		file.close();
		EXPECT_TRUE(static_cast<bool>(file));
	}
	auto epoch = reopened.begin_read_epoch();
	std::array<std::int32_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> regret_scratch{};
	std::array<std::uint64_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> mass_scratch{};
	EXPECT_THROW(reopened.pin_read(1U, { 54U }, 1, 0U, 1U, 2U, 0U,
		epoch, regret_scratch.data(), mass_scratch.data()), std::invalid_argument);
}

TEST_CASE(multiway_external_mutation_guard_preserves_owned_admission_gate)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto page_config = config(directory.path());
	page_config.maximum_wal_bytes = 65536U;
	page_config.segment_target_bytes = 65536U;
	MultiwayExternalCompactPages pages(page_config, 16U, 16000U);
	pages.close_read_epoch_admission();
	std::atomic<bool> foreign_writer_rejected{ false };
	std::thread foreign_writer([&pages, &foreign_writer_rejected] {
		try
		{
			auto guard = pages.begin_mutation_guard();
		}
		catch (const std::logic_error&)
		{
			foreign_writer_rejected.store(true, std::memory_order_relaxed);
		}
	});
	foreign_writer.join();
	EXPECT_TRUE(foreign_writer_rejected.load(std::memory_order_relaxed));
	auto owner_guard = pages.begin_mutation_guard();
	pages.open_read_epoch_admission();
	EXPECT_THROW(pages.begin_read_epoch(), std::logic_error);
	owner_guard.reset();
	auto reopened_epoch = pages.begin_read_epoch();
	reopened_epoch.reset();
}

TEST_CASE(multiway_external_record_store_rejects_invalid_batches_without_publication)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	MultiwayExternalRecordStore store(config(directory.path()), 4U);
	auto unsorted = records(4U);
	std::swap(unsorted[0], unsorted[1]);
	EXPECT_THROW(store.append_batch(1U, 0U, unsorted), std::invalid_argument);
	EXPECT_EQ(store.record_count(), 0U);
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "CURRENT"));
	const std::vector<MultiwayExternalRecord> wrong_width = { { 7U, { 1U, 2U } } };
	EXPECT_THROW(store.append_batch(1U, 0U, wrong_width), std::invalid_argument);
	EXPECT_EQ(store.record_count(), 0U);
}

TEST_CASE(multiway_external_record_store_discards_a_partial_uncommitted_wal)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	{
		std::ofstream wal(directory.path() / "BATCH.wal", std::ios::binary);
		wal << "partial";
	}
	MultiwayExternalRecordStore recovered(config(directory.path()), 4U);
	EXPECT_EQ(recovered.record_count(), 0U);
	EXPECT_TRUE(!std::filesystem::exists(directory.path() / "BATCH.wal"));
}

TEST_CASE(multiway_external_record_store_replays_a_committed_wal_after_segment_failure)
{
	using namespace texas::solver::multiway;
	TestDirectory directory;
	{
		MultiwayExternalRecordStore store(config(directory.path()), 4U);
		std::ofstream collision(directory.path() / "run_1.dat", std::ios::binary);
		collision << "reserved test collision";
		collision.close();
		EXPECT_THROW(store.append_batch(1U, 99U, records(30U)), std::runtime_error);
		EXPECT_EQ(store.record_count(), 0U);
	}
	{
		MultiwayExternalRecordStore recovered(config(directory.path()), 4U);
		EXPECT_EQ(recovered.record_count(), 2U);
		std::vector<std::uint8_t> payload;
		EXPECT_TRUE(recovered.lookup(32U, payload));
		EXPECT_EQ(payload[0], 32U);
	}
}

TEST_CASE(multiway_external_coordinator_reuses_admission_scratch_after_rejection)
{
	using namespace texas;
	using namespace texas::solver::multiway;
	TestDirectory directory;
	auto limits = MultiwaySolverLimits{};
	limits.worker_count = 2U;
	limits.trajectories_per_batch = 8U;
	limits.max_public_states = 6U;
	limits.max_sparse_rows = 3U;
	limits.max_sparse_values = 12U;
	limits.max_worker_delta_entries = 4U;
	limits.storage_backend = MultiwaySolverLimits::StorageBackend::ExternalCompactInt32;
	limits.external_storage.directory = directory.path();
	limits.external_storage.public_catalog_cache_bytes = 65536U;
	limits.external_storage.row_page_cache_bytes = 65536U;
	limits.external_storage.maximum_wal_bytes = 65536U;
	limits.external_storage.segment_target_bytes = 65536U;
	limits.external_storage.compaction_fan_in = 2U;
	limits.external_storage.compaction_scratch_bytes = 65536U;
	limits.external_storage.disk_reserve_bytes = 1024U * 1024U;
	limits.external_storage.synchronous_durability = false;
	MultiwayCFRConfig cfr;
	cfr.player_count = 2;
	MultiwaySolverCoordinator coordinator(MultiwaySolveRequest(external_test_root(), cfr, limits));
	const auto scratch_bytes_before_oversize =
		coordinator.memory_snapshot().admission_scratch.retained_capacity_bytes;
	const std::vector<MultiwaySparseRowShape> oversized_candidates = {
		{ { { 100U }, 0 }, 1U, 1U },
		{ { { 200U }, 0 }, 1U, 1U },
		{ { { 300U }, 0 }, 1U, 1U },
		{ { { 400U }, 0 }, 1U, 1U },
	};
	EXPECT_THROW(coordinator.admit_prepared_batch({}, {}, oversized_candidates), std::length_error);
	EXPECT_EQ(coordinator.memory_snapshot().admission_scratch.retained_capacity_bytes,
		scratch_bytes_before_oversize);
	const MultiwayInfosetId infoset{ coordinator.root().public_state.id, 0 };
	MultiwayExternalGenerationManifest before{};
	{
		auto lease = coordinator.acquire_checkpoint_lease();
		before = lease.external_storage()->current_manifest();
	}
	EXPECT_THROW(coordinator.admit_infoset_row({ infoset, 1U, 2U }), std::invalid_argument);
	{
		auto lease = coordinator.acquire_checkpoint_lease();
		const auto& after_rejection = lease.external_storage()->current_manifest();
		EXPECT_EQ(after_rejection.generation, before.generation);
		EXPECT_EQ(after_rejection.committed_batch_number, before.committed_batch_number);
		EXPECT_EQ(after_rejection.row_generation, before.row_generation);
		EXPECT_EQ(after_rejection.row_count, before.row_count);
		EXPECT_EQ(after_rejection.logical_value_count, before.logical_value_count);
	}
	const auto action_count = static_cast<std::uint8_t>(coordinator.root().public_state.legal_actions.size());
	coordinator.admit_infoset_row({ infoset, 1U, action_count });
	EXPECT_TRUE(coordinator.has_infoset_row(infoset));
	MultiwayExternalGenerationManifest after_insert{};
	{
		auto lease = coordinator.acquire_checkpoint_lease();
		const auto& after_retry = lease.external_storage()->current_manifest();
		EXPECT_EQ(after_retry.row_count, before.row_count + 1U);
		EXPECT_EQ(after_retry.logical_value_count, before.logical_value_count + action_count);
		after_insert = after_retry;
	}
	coordinator.admit_infoset_row({ infoset, 1U, action_count });
	{
		auto lease = coordinator.acquire_checkpoint_lease();
		const auto& after_existing = lease.external_storage()->current_manifest();
		EXPECT_EQ(after_existing.generation, after_insert.generation);
		EXPECT_EQ(after_existing.row_count, after_insert.row_count);
		EXPECT_EQ(after_existing.logical_value_count, after_insert.logical_value_count);
	}
}
