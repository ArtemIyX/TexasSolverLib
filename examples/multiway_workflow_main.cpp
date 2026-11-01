#include <cstdlib>
#include <cstdio>
#include <exception>
#include "solver/multiway/blueprint/multiway_artifact.hpp"
#include "solver/multiway/blueprint/multiway_training_checkpoint_artifact.hpp"
#include "solver/multiway/blueprint/multiway_blueprint_trainer.hpp"
#include "solver/multiway/blueprint/multiway_blueprint_policy_provider.hpp"
#include "solver/multiway/blueprint/multiway_blueprint_config.hpp"
#include "solver/multiway/abstraction/multiway_future_bucket.hpp"
#include "solver/multiway/abstraction/multiway_bucket_catalog.hpp"
#include "solver/multiway/abstraction/multiway_bucket_artifact_writer.hpp"
#include "solver/multiway/abstraction/multiway_bucket_generation.hpp"
#include "solver/multiway/workflow/multiway_workflow_config.hpp"
#include "solver/multiway/workflow/multiway_training_report.hpp"
#include "solver/multiway/workflow/multiway_lookup_qualification.hpp"
#include "solver/multiway/workflow/multiway_staged_qualification.hpp"
#include "solver/multiway/workflow/multiway_evidence.hpp"
#include "solver/multiway/workflow/multiway_artifact_preflight.hpp"
#include "solver/multiway/workflow/multiway_f1_acceptance.hpp"
#include "solver/multiway/workflow/multiway_workflow_path_policy.hpp"
#include "solver/multiway/workflow/multiway_diagnostic_journal.hpp"
#include "solver/multiway/workflow/multiway_pb12_coverage.hpp"
#include "solver/multiway/engine/multiway_memory.hpp"
#include "solver/multiway/engine/multiway_external_storage.hpp"
#include "core/canonical_combo.hpp"
#include "logging/config.hpp"
#include "logging/log.hpp"
#include "logging/progress.hpp"
#include "util/tracy.hpp"

#include <filesystem>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>
#include <memory>
#include <optional>
#include <sstream>
#include "core/atomic_publish.hpp"

namespace
{
	void report_external_export_progress(
		const texas::solver::multiway::MultiwayExternalExportProfile& profile,
		std::uint64_t elapsed_nanoseconds, void*) noexcept
	{
		std::fprintf(stderr,
			"external_export_progress elapsed_ns=%llu pages=%llu rows=%llu actions=%llu encoded_bytes=%llu stream_write_bytes=%llu pin_ns=%llu unpin_ns=%llu locate_ns=%llu cache_find_ns=%llu victim_ns=%llu store_lookup_ns=%llu decode_ns=%llu zero_ns=%llu decoded_pages=%llu zero_pages=%llu index_opens=%llu index_reads=%llu range_skips=%llu membership_misses=%llu data_opens=%llu data_reads=%llu requested_read_bytes=%llu index_open_ns=%llu index_search_ns=%llu data_open_ns=%llu data_read_ns=%llu sampled_rows=%llu average_sample_ns=%llu quantize_sample_ns=%llu writer_sample_ns=%llu writer_samples=%llu validation_sample_ns=%llu payload_hash_sample_ns=%llu policy_hash_sample_ns=%llu encoding_sample_ns=%llu flushes=%llu\n",
			static_cast<unsigned long long>(elapsed_nanoseconds),
			static_cast<unsigned long long>(profile.pages),
			static_cast<unsigned long long>(profile.rows),
			static_cast<unsigned long long>(profile.actions),
			static_cast<unsigned long long>(profile.encoded_bytes),
			static_cast<unsigned long long>(profile.stream_write_bytes),
			static_cast<unsigned long long>(profile.pin_nanoseconds),
			static_cast<unsigned long long>(profile.unpin_nanoseconds),
			static_cast<unsigned long long>(profile.page_locate_nanoseconds),
			static_cast<unsigned long long>(profile.page_cache_find_nanoseconds),
			static_cast<unsigned long long>(profile.page_victim_nanoseconds),
			static_cast<unsigned long long>(profile.page_store_lookup_nanoseconds),
			static_cast<unsigned long long>(profile.page_decode_nanoseconds),
			static_cast<unsigned long long>(profile.page_zero_nanoseconds),
			static_cast<unsigned long long>(profile.page_decoded_count),
			static_cast<unsigned long long>(profile.page_zero_count),
			static_cast<unsigned long long>(profile.page_index_opens),
			static_cast<unsigned long long>(profile.page_index_reads),
			static_cast<unsigned long long>(profile.page_run_range_skips),
			static_cast<unsigned long long>(profile.page_membership_misses),
			static_cast<unsigned long long>(profile.page_data_opens),
			static_cast<unsigned long long>(profile.page_data_reads),
			static_cast<unsigned long long>(profile.page_requested_read_bytes),
			static_cast<unsigned long long>(profile.page_index_open_nanoseconds),
			static_cast<unsigned long long>(profile.page_index_search_nanoseconds),
			static_cast<unsigned long long>(profile.page_data_open_nanoseconds),
			static_cast<unsigned long long>(profile.page_data_read_nanoseconds),
			static_cast<unsigned long long>(profile.sampled_rows),
			static_cast<unsigned long long>(profile.sampled_average_nanoseconds),
			static_cast<unsigned long long>(profile.sampled_quantize_nanoseconds),
			static_cast<unsigned long long>(profile.sampled_writer_nanoseconds),
			static_cast<unsigned long long>(profile.writer_sampled_rows),
			static_cast<unsigned long long>(profile.writer_sampled_validation_nanoseconds),
			static_cast<unsigned long long>(profile.writer_sampled_payload_hash_nanoseconds),
			static_cast<unsigned long long>(profile.writer_sampled_policy_hash_nanoseconds),
			static_cast<unsigned long long>(profile.writer_sampled_encoding_nanoseconds),
			static_cast<unsigned long long>(profile.writer_flushes));
		std::fflush(stderr);
	}

	enum class Workflow
	{
		Train,
		Buckets,
		Inspect,
		Evaluate,
		Finalize
	};

	texas::solver::multiway::MultiwayEvidenceHeader make_evidence_header(
		std::uint32_t schema_version,
		texas::solver::multiway::MultiwayModelIdentity model_identity,
		std::uint64_t workflow_fingerprint)
	{
		using namespace texas::solver::multiway;
		const auto environment = [](const char* name) {
			const auto* value = std::getenv(name);
			return value == nullptr || *value == '\0' ? std::string("unknown") : std::string(value);
		};
		MultiwayEvidenceHeader header;
		header.schema_version = schema_version;
		const auto binary = multiway_binary_provenance();
		header.producer.git_commit = std::string(binary.source_commit);
		header.producer.binary_source_commit = std::string(binary.source_commit);
		header.producer.binary_dirty_state = std::string(binary.dirty_state);
		header.producer.build_configuration = std::string(binary.build_configuration);
		header.producer.compiler_identity = std::string(binary.compiler_identity);
		header.producer.run_checkout_commit = environment("TEXASSOLVER_RUN_CHECKOUT_COMMIT");
		header.producer.model_identity = model_identity;
		header.producer.workflow_config_fingerprint = workflow_fingerprint;
		header.producer.artifact_schemas = { 4U, 2U, 1U };
		return header;
	}

	int print_binary_provenance()
	{
		const auto provenance = texas::solver::multiway::multiway_binary_provenance();
		std::cout << "{\"binary_source_commit\":\"" << provenance.source_commit
				  << "\",\"binary_dirty_state\":\"" << provenance.dirty_state
				  << "\",\"binary_compiler_identity\":\"" << provenance.compiler_identity
				  << "\",\"binary_build_configuration\":\"" << provenance.build_configuration
				  << "\",\"evidence_schema_version\":" << provenance.evidence_schema_version
				  << ",\"training_report_schema_version\":" << provenance.training_report_schema_version
				  << ",\"checkpoint_artifact_schema_version\":" << provenance.checkpoint_artifact_schema_version
				  << "}\n";
		return EXIT_SUCCESS;
	}

	Workflow workflow_from_name(std::string_view name)
	{
		if (name == "train")
			return Workflow::Train;
		if (name == "buckets")
			return Workflow::Buckets;
		if (name == "inspect")
			return Workflow::Inspect;
		if (name == "finalize")
			return Workflow::Finalize;
		return Workflow::Evaluate;
	}

	void print_help(std::string_view name, Workflow workflow)
	{
		std::cout << "TexasSolver multiway " << name << " workflow\n"
				  << "Usage: " << name << " [options]\n\n"
				  << "Options:\n"
				  << "  --help                 Show this help\n"
				  << "  --config <path>       Versioned workflow configuration\n"
				  << "  --seed <integer>       Deterministic seed\n";
		std::cout << "  --tiny                 Run the bounded disk qualification pipeline\n";
		std::cout << "  --log-config <path>    TOML logging configuration\n"
				  << "  --log-level <level>    Logging threshold\n"
				  << "  --log-file <path>      Enable rotating general log file\n"
				  << "  --log-color <mode>     auto, always, or never\n"
				  << "  --no-console-log       Disable console logging\n"
				  << "  --no-file-log          Disable general file logging\n"
				  << "  --no-log               Disable all logging sinks\n"
				  << "  --quiet                Disable console logs and progress\n";
		if (workflow == Workflow::Train)
		{
			std::cout << "  --batches <integer>    Bounded training batches (0 requires --resume or --pb12-coverage-only)\n"
					  << "  --profile-external-export  Collect bounded External export timings\n"
					  << "  --pb12-targeted-coverage  Admit the captured PB-12 rows before training\n"
					  << "  --pb12-disk-amplification-bound Enforce the PB-12 fixed 3x external-store bound\n"
					  << "  --pb12-coverage-only  Admit, export, and replay those rows without random batches\n"
					  << "  --input <path>         Verified bucket artifact\n"
					  << "  --output <path>        Full blueprint artifact\n"
					  << "  --report <path>        JSON training report\n"
					  << "  --checkpoint-dir <dir> Output directory for incomplete runs\n"
					  << "  --resume <path>        Checkpoint to resume\n"
					  << "  --external-storage-snapshot-dir <dir>  Isolated External store copy for checkpoint-only resume\n"
					  << "  --progress <true|false>  Print training progress (default true)\n"
					  << "  --progress-every <N>  Print training progress every N batches\n"
					  << "  --progress-memory <true|false>  Show working-set telemetry\n"
					  << "  --progress-speed <true|false>  Show interval and overall trajectories per second\n";
			std::cout << "  --threads <1..16>      Training worker override\n"
					  << "  --pin-workers <true|false>  Pin training workers to logical processors\n"
					  << "  --scheduler <fixed|static-block|dynamic>  Training worker scheduler\n"
					  << "  --dynamic-chunk-size <N>  Dynamic scheduler chunk size\n"
					  << "  --authorize-50m       Explicitly authorize the 50M qualification stage\n";
		}
		else if (workflow == Workflow::Buckets)
		{
			std::cout << "  --output <path>        Atomically published bucket artifact\n"
					  << "  --checkpoint-dir <dir> Resume/checkpoint directory\n"
					  << "  --threads <integer>   Bucket worker count (default physical-core cap)\n";
			std::cout << "  --benchmark-start <integer>   Global catalog start index\n"
					  << "  --benchmark-tables <integer>  Run bounded benchmark\n"
					  << "  --benchmark-mode <mode>       build-only or end-to-end\n";
		}
		else if (workflow == Workflow::Inspect)
		{
			std::cout << "  --input <path>         Artifact to inspect\n"
					  << "  --report <path>        Atomically published JSON inspection report\n"
					  << "  --progress <true|false>  Print inspection progress (default true)\n"
					  << "  --progress-every <N>  Print progress every N tables\n"
					  << "  --hash <parallel|legacy|both>  Inspection fingerprint mode\n";
		}
		else if (workflow == Workflow::Finalize)
		{
			std::cout << "  --bucket-report <path>       Bucket inspection report\n"
					  << "  --training-report <path>     Training report\n"
					  << "  --equivalence-report <path> Checkpoint equivalence report\n"
					  << "  --lookup-first <path>        First lookup report\n"
					  << "  --lookup-second <path>       Second lookup report\n"
					  << "  --operator <id>              Human operator identifier\n"
					  << "  --start-utc <timestamp>      Human-run start timestamp\n"
					  << "  --end-utc <timestamp>        Human-run end timestamp\n"
					  << "  --command <text>             Exact human command\n"
					  << "  --machine-report <path>      Machine provenance report\n"
					  << "  --exit-code <integer>        Human command exit code\n"
					  << "  --output <path>              final_acceptance.json\n";
		}
		else
		{
			std::cout << "  --artifacts <dir>      Verified artifact directory\n"
					  << "  --duplicates <integer> Duplicate deal count\n"
					  << "  --diagnostic-limit <0..16> Capture bounded public context for missing infosets\n";
		}
	}

	int run_tiny_pipeline()
	{
		using namespace texas;
		using namespace texas::solver::multiway;
		const auto directory = std::filesystem::temp_directory_path() / "texas_solver_f2_tiny";
		std::filesystem::create_directories(directory);
		const auto identity = make_multiway_model_identity(MultiwayBlueprintConfig{});
		MultiwayFutureBucketProfile profile;
		profile.flop_bucket_count = 2U;
		profile.turn_bucket_count = 2U;
		profile.river_bucket_count = 2U;
		const std::vector<MultiwayBucketBoardRequest> boards = {
			{ Street::Flop, { 0U, 5U, 10U } }, { Street::Turn, { 0U, 5U, 10U, 15U } }
		};
		const auto bucket = build_multiway_future_bucket_artifact(identity, boards, profile);
		const auto bucket_path = directory / "future-buckets.bin";
		save_multiway_future_bucket_artifact_atomic(bucket_path, bucket);
		const auto loaded_bucket = load_multiway_future_bucket_artifact(bucket_path, identity);
		if (loaded_bucket.registry().identity() != identity)
			throw std::runtime_error("bucket identity mismatch");

		MultiwayBlueprintSnapshot snapshot;
		snapshot.identity = identity;
		snapshot.public_state = { 71U };
		snapshot.infoset = { { 71U }, 0 };
		snapshot.trajectories = 1U;
		snapshot.training.trajectories = 1U;
		snapshot.training.deterministic_seed = 7U;
		snapshot.actions = { { { MultiwayAction::Check, 0U, 0, 17U }, 65535U } };
		snapshot.validate();
		const auto root_path = directory / "root.bin";
		MultiwayBlueprintArtifacts::save_atomic(root_path, snapshot);
		const auto loaded_root = MultiwayBlueprintArtifacts::load_verified(root_path, identity);
		if (MultiwayBlueprintArtifacts::snapshot_hash(loaded_root.snapshot) != MultiwayBlueprintArtifacts::snapshot_hash(snapshot))
		{
			throw std::runtime_error("root artifact hash mismatch");
		}

		MultiwayFullBlueprintArtifact full;
		full.identity = identity;
		full.training = snapshot.training;
		full.rows = { { { { 71U }, 0 }, 0U, 17U, { { { MultiwayAction::Check, 0U, 0, 17U }, 65535U } } } };
		const auto full_path = directory / "full-blueprint.bin";
		MultiwayFullBlueprintArtifacts::save_atomic(full_path, full);
		const auto loaded_full = MultiwayFullBlueprintArtifacts::load_verified(full_path, identity);
		if (loaded_full.rows.size() != 1U)
			throw std::runtime_error("full blueprint row count mismatch");
		std::cout << "tiny F2 pipeline passed: buckets=1 root_rows=1 full_rows="
				  << loaded_full.rows.size() << "\n";
		return EXIT_SUCCESS;
	}

	void save_bucket_manifest_atomic(const std::filesystem::path& path,
		const texas::solver::multiway::MultiwayWorkflowConfig& workflow,
		const texas::solver::multiway::MultiwayBucketArtifactInspection& report,
		std::uintmax_t byte_length)
	{
		const auto temporary = path.string() + ".tmp";
		std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
		if (!output)
			throw std::runtime_error("cannot open bucket manifest");
		output << "{\n  \"config_fingerprint\": " << workflow.fingerprint()
			   << ",\n  \"identity\": " << report.identity.combined_hash
			   << ",\n  \"byte_length\": " << byte_length
			   << ",\n  \"flop_tables\": " << report.flop_tables
			   << ",\n  \"turn_tables\": " << report.turn_tables
			   << ",\n  \"river_tables\": " << report.river_tables
			   << ",\n  \"live_assignments\": " << report.live_assignments
			   << ",\n  \"payload_hash\": " << report.payload_hash << "\n}\n";
		output.close();
		texas::core::publish_atomic_replace(temporary, path, "cannot publish bucket manifest");
	}

	std::uint64_t estimate_full_blueprint_bytes(
		const texas::solver::multiway::MultiwayWorkflowConfig& workflow)
	{
		using namespace texas::solver::multiway;
		constexpr std::uint64_t max_actions_per_row = 64U;
		constexpr std::uint64_t fixed_bytes = 256U;
		const auto row_bytes = static_cast<std::uint64_t>(sizeof(MultiwayBlueprintRow));
		const auto action_bytes = static_cast<std::uint64_t>(sizeof(MultiwayQuantizedRootAction));
		if (action_bytes != 0U && max_actions_per_row > (std::numeric_limits<std::uint64_t>::max() - row_bytes) / action_bytes)
		{
			throw std::length_error("blueprint size estimate overflows");
		}
		const auto per_row = row_bytes + max_actions_per_row * action_bytes;
		if (workflow.maximum_sparse_rows > (std::numeric_limits<std::uint64_t>::max() - fixed_bytes) / per_row)
		{
			throw std::length_error("blueprint size estimate overflows");
		}
		return fixed_bytes + workflow.maximum_sparse_rows * per_row;
	}

	int run_buckets(const std::filesystem::path& config_path, const std::filesystem::path& output_path,
		const std::filesystem::path& requested_checkpoint_dir, std::uint32_t requested_threads)
	{
		using namespace texas::solver::multiway;
		const auto path_policy = make_default_multiway_workflow_path_policy();
		const auto authorized_output_path = authorize_multiway_workflow_path(
			path_policy, output_path, MultiwayWorkflowPathKind::OutputFile);
		const auto checkpoint_dir = requested_checkpoint_dir.empty()
			? std::filesystem::path{}
			: authorize_multiway_workflow_path(
				  path_policy, requested_checkpoint_dir, MultiwayWorkflowPathKind::OutputDirectory);
		const auto authorized_temporary = authorize_multiway_workflow_path(
			path_policy, authorized_output_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		auto manifest_path = authorized_output_path;
		manifest_path.replace_extension(".manifest");
		manifest_path = authorize_multiway_workflow_path(
			path_policy, manifest_path, MultiwayWorkflowPathKind::OutputFile);
		const auto authorized_progress_path = checkpoint_dir.empty()
			? std::filesystem::path{}
			: authorize_multiway_workflow_path(
				  path_policy, checkpoint_dir / "latest.progress", MultiwayWorkflowPathKind::AppendFile);
		const auto authorized_manifest_temporary = authorize_multiway_workflow_path(
			path_policy, manifest_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		const auto authorized_progress_temporary = authorized_progress_path.empty()
			? std::filesystem::path{}
			: authorize_multiway_workflow_path(
				  path_policy, authorized_progress_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		(void)authorized_manifest_temporary;
		(void)authorized_progress_temporary;
		const auto resolved_output_path = authorized_output_path;
		const auto resolved_checkpoint_dir = checkpoint_dir;
		std::cout << "texas_multiway_buckets: starting bucket generation\n"
				  << "  config=" << config_path.string() << "\n"
				  << "  output=" << resolved_output_path.string() << "\n"
				  << "  checkpoint_dir="
				  << (resolved_checkpoint_dir.empty() ? std::string("<disabled>") : resolved_checkpoint_dir.string()) << "\n"
				  << "  requested_threads=" << requested_threads << std::endl;
		const auto workflow = load_multiway_workflow_config(config_path);
		const auto identity = make_multiway_model_identity(workflow.model);
		MultiwayBucketBaselineProfile profile = MultiwayBucketBaselineProfile::standard();
		profile.flop_bucket_count = workflow.model.flop_bucket_count;
		profile.turn_bucket_count = workflow.model.turn_bucket_count;
		profile.river_bucket_count = workflow.model.river_bucket_count;
		const auto temporary = authorized_temporary;
		if (!resolved_output_path.parent_path().empty())
			std::filesystem::create_directories(resolved_output_path.parent_path());
		const auto expected_tables = multiway_bucket_board_count(texas::core::Street::Flop) + multiway_bucket_board_count(texas::core::Street::Turn) + multiway_bucket_board_count(texas::core::Street::River);
		const auto hardware_threads = multiway_bucket_hardware_thread_count();
		const auto effective_threads = resolve_multiway_bucket_thread_count(
			requested_threads, hardware_threads);
		std::cout << "bucket generation goal:\n"
				  << "  profile=" << workflow.profile_id
				  << " kind=" << static_cast<unsigned>(workflow.profile_kind)
				  << " schema=" << workflow.schema_version << "\n"
				  << "  model_identity=" << identity.combined_hash
				  << " config_fingerprint=" << workflow.fingerprint() << "\n"
				  << "  players=" << static_cast<unsigned>(workflow.model.player_count)
				  << " buckets=" << workflow.model.flop_bucket_count << '/'
				  << workflow.model.turn_bucket_count << '/'
				  << workflow.model.river_bucket_count
				  << " seed=" << workflow.deterministic_seed << "\n"
				  << "  tables=" << expected_tables
				  << " chunk_size=" << MULTIWAY_BUCKET_GENERATION_CHUNK_SIZE
				  << " hardware_threads=" << hardware_threads
				  << " physical_cores=" << multiway_bucket_physical_core_count()
				  << " effective_threads=" << effective_threads << std::endl;
		if (!checkpoint_dir.empty())
			std::filesystem::create_directories(checkpoint_dir);
		constexpr std::uint64_t max_table_bytes = 2U + 5U + 4U + static_cast<std::uint64_t>(MULTIWAY_HOLE_COMBINATION_COUNT) * 4U;
		if (expected_tables > (std::numeric_limits<std::uint64_t>::max() - 116U) / max_table_bytes)
		{
			throw std::length_error("bucket artifact size estimate overflows");
		}
		const auto estimated_bytes = 116U + expected_tables * max_table_bytes;
		const auto progress_path = authorized_progress_path;
		preflight_multiway_artifact({ resolved_output_path,
			temporary,
			progress_path,
			identity,
			expected_tables,
			estimated_bytes,
			workflow.disk_space_requirement_bytes == 0U
				? estimated_bytes
				: workflow.disk_space_requirement_bytes,
			estimate_multiway_bucket_generation_process_memory_bytes(
				requested_threads, hardware_threads, MULTIWAY_BUCKET_GENERATION_CHUNK_SIZE),
			workflow.process_memory_limit_bytes });
		std::unique_ptr<MultiwayBucketArtifactWriter> writer;
		if (!resolved_checkpoint_dir.empty() && std::filesystem::exists(temporary) && std::filesystem::exists(progress_path))
		{
			writer = std::make_unique<MultiwayBucketArtifactWriter>(MultiwayBucketArtifactWriter::resume(
				temporary, identity, expected_tables,
				load_multiway_bucket_progress(progress_path, identity, expected_tables)));
		}
		else
		{
			if (std::filesystem::exists(temporary))
			{
				throw std::runtime_error("bucket temporary artifact has no verified resume sidecar");
			}
			writer = std::make_unique<MultiwayBucketArtifactWriter>(temporary, identity, expected_tables);
		}
		const auto already_written = writer->progress().table_count;
		const auto progress_start = std::chrono::steady_clock::now();
		const auto publish_checkpoint = [&]() {
			if (resolved_checkpoint_dir.empty())
				return;
			writer->flush_checkpoint();
			save_multiway_bucket_progress_atomic(resolved_checkpoint_dir / "latest.progress", identity,
				expected_tables, writer->progress());
			const auto completed = writer->progress().table_count;
			const auto elapsed = std::chrono::duration<double>(
				std::chrono::steady_clock::now() - progress_start)
									 .count();
			const auto rate = elapsed > 0.0
				? static_cast<double>(completed - already_written) / elapsed
				: 0.0;
			const auto remaining = rate > 0.0
				? static_cast<double>(expected_tables - completed) / rate
				: 0.0;
			const auto percentage = expected_tables == 0U
				? 100.0
				: 100.0 * static_cast<double>(completed) / static_cast<double>(expected_tables);
			std::cout << "bucket progress: tables=" << completed << '/' << expected_tables
					  << " (" << std::fixed << std::setprecision(2) << percentage << "%)"
					  << " rate=" << rate << "/s elapsed=" << elapsed
					  << "s eta=" << remaining << "s\n";
		};
		const auto build_chunk = [identity, profile](
									 std::uint64_t begin_index,
									 std::uint64_t end_index,
									 std::vector<MultiwayBucketTable>& tables) {
			build_multiway_baseline_bucket_chunk(
				identity, profile, begin_index, end_index, tables);
		};
		const auto direct_build_chunk = [identity, profile](std::uint64_t begin_index,
											std::uint64_t end_index,
											std::vector<std::uint8_t>& payload) {
			build_multiway_baseline_direct_serialized_chunk(identity, profile, begin_index, end_index, payload);
		};
		try
		{
			generate_multiway_bucket_serialized_chunks(
				already_written, expected_tables,
				{ requested_threads, MULTIWAY_BUCKET_GENERATION_CHUNK_SIZE, 0U, nullptr, direct_build_chunk },
				build_chunk,
				[&](std::uint64_t begin_index, std::uint64_t table_count, std::vector<std::uint8_t>& payload) {
					if (begin_index != writer->progress().table_count)
					{
						throw std::logic_error("bucket chunks were published out of order");
					}
					writer->append_serialized_chunk(table_count, payload);
					const auto completed = begin_index + table_count;
					const auto flop_end = multiway_bucket_board_count(texas::core::Street::Flop);
					const auto turn_end = flop_end + multiway_bucket_board_count(texas::core::Street::Turn);
					if (!resolved_checkpoint_dir.empty() && (completed % 4096U == 0U || completed == flop_end || completed == turn_end || completed == expected_tables))
					{
						publish_checkpoint();
					}
				});
		}
		catch (...)
		{
			try
			{
				publish_checkpoint();
			}
			catch (...)
			{
			}
			throw;
		}
		writer->finish(resolved_output_path);
		const auto inspection = inspect_multiway_bucket_artifact(resolved_output_path, identity);
		if (inspection.flop_tables != multiway_bucket_board_count(texas::core::Street::Flop) || inspection.turn_tables != multiway_bucket_board_count(texas::core::Street::Turn) || inspection.river_tables != multiway_bucket_board_count(texas::core::Street::River))
		{
			throw std::runtime_error("published bucket artifact has incomplete canonical coverage");
		}
		save_bucket_manifest_atomic(manifest_path, workflow, inspection, std::filesystem::file_size(resolved_output_path));
		std::cout << "published bucket artifact: tables=" << writer->progress().table_count
				  << " bytes=" << writer->progress().byte_length << "\n";
		return EXIT_SUCCESS;
	}

	int run_bucket_benchmark(const std::filesystem::path& config_path, std::uint64_t start_index,
		std::uint64_t table_count, std::uint32_t requested_threads, bool publish)
	{
		using namespace texas::solver::multiway;
		const auto total_tables = multiway_bucket_board_count(texas::core::Street::Flop) + multiway_bucket_board_count(texas::core::Street::Turn) + multiway_bucket_board_count(texas::core::Street::River);
		if (table_count == 0U || start_index > total_tables || table_count > total_tables - start_index)
		{
			throw std::invalid_argument("benchmark range exceeds the bucket catalog");
		}
		const auto workflow = load_multiway_workflow_config(config_path);
		const auto identity = make_multiway_model_identity(workflow.model);
		auto profile = MultiwayBucketBaselineProfile::standard();
		profile.flop_bucket_count = workflow.model.flop_bucket_count;
		profile.turn_bucket_count = workflow.model.turn_bucket_count;
		profile.river_bucket_count = workflow.model.river_bucket_count;
		std::uint64_t checksum = 0U;
		MultiwayBucketGenerationStats stats;
		const auto output = std::filesystem::temp_directory_path() / ("texas_solver_bucket_benchmark_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");
		const auto temporary = output.string() + ".tmp";
		std::unique_ptr<MultiwayBucketArtifactWriter> writer;
		if (publish)
			writer = std::make_unique<MultiwayBucketArtifactWriter>(temporary, identity, table_count);
		const auto start = std::chrono::steady_clock::now();
		const auto direct_build = [identity, profile](std::uint64_t begin, std::uint64_t end,
									  std::vector<std::uint8_t>& payload) {
			build_multiway_baseline_direct_serialized_chunk(identity, profile, begin, end, payload);
		};
		generate_multiway_bucket_serialized_chunks(start_index, start_index + table_count, { requested_threads, MULTIWAY_BUCKET_GENERATION_CHUNK_SIZE, 0U, &stats, direct_build }, [identity, profile](std::uint64_t begin, std::uint64_t end, std::vector<MultiwayBucketTable>& tables) { build_multiway_baseline_bucket_chunk(identity, profile, begin, end, tables); }, [&checksum, &writer, publish](std::uint64_t, std::uint64_t count, std::vector<std::uint8_t>& payload) {
            for (const auto byte : payload) checksum = checksum * 131U + byte;
            if (publish) writer->append_serialized_chunk(count, payload); });
		const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		if (publish)
		{
			writer->finish(output);
			std::filesystem::remove(output);
		}
		std::cout << "bucket benchmark,mode=" << (publish ? "end-to-end" : "build-only") << ",start=" << start_index
				  << ",tables=" << table_count
				  << ",threads=" << requested_threads << ",seconds=" << seconds
				  << ",tables_per_second=" << static_cast<double>(table_count) / seconds
				  << ",hardware_threads=" << multiway_bucket_hardware_thread_count()
				  << ",physical_cores=" << multiway_bucket_physical_core_count()
				  << ",checksum=" << checksum << ",chunks_built=" << stats.chunks_built
				  << ",chunks_published=" << stats.chunks_published
				  << ",ready_high_watermark=" << stats.ready_queue_high_watermark
				  << ",worker_wait_ns=" << stats.worker_wait_nanoseconds
				  << ",publish_wait_ns=" << stats.ordered_publish_wait_nanoseconds
				  << ",worker_active_ns=" << stats.worker_active_nanoseconds << "\n";
		return EXIT_SUCCESS;
	}

	int run_inspect(const std::filesystem::path& config_path, const std::filesystem::path& input_path,
		const std::filesystem::path& report_path, bool progress_enabled,
		std::uint64_t progress_interval, std::uint32_t requested_threads,
		texas::solver::multiway::MultiwayBucketInspectionHashMode hash_mode)
	{
		using namespace texas::solver::multiway;
		const auto path_policy = make_default_multiway_workflow_path_policy();
		const auto authorized_input_path = authorize_multiway_workflow_path(
			path_policy, input_path, MultiwayWorkflowPathKind::InputFile);
		const auto authorized_report_path = report_path.empty()
			? std::filesystem::path{}
			: authorize_multiway_workflow_path(
				  path_policy, report_path, MultiwayWorkflowPathKind::OutputFile);
		if (!authorized_report_path.empty() && authorized_report_path == authorized_input_path)
			throw std::invalid_argument("inspection input and report paths must differ");
		const auto workflow = load_multiway_workflow_config(config_path);
		MultiwayBucketBaselineProfile bucket_profile;
		bucket_profile.feature_version = workflow.model.bucket_model_version;
		bucket_profile.flop_bucket_count = workflow.model.flop_bucket_count;
		bucket_profile.turn_bucket_count = workflow.model.turn_bucket_count;
		bucket_profile.river_bucket_count = workflow.model.river_bucket_count;
		const auto expected_bucket_identity = make_multiway_model_identity(workflow.model);
		auto progress_phase = hash_mode == MultiwayBucketInspectionHashMode::Legacy || requested_threads == 1U
			? "legacy-stream"
			: "parallel-tree";
		const auto report = inspect_multiway_bucket_artifact(
			authorized_input_path, make_multiway_model_identity(workflow.model),
			MultiwayBucketInspectionOptions{ requested_threads, hash_mode },
			progress_enabled ? MultiwayBucketInspectionProgressCallback(
								   [&progress_phase](std::uint64_t completed, std::uint64_t total) {
									   if (completed == 0U)
										   progress_phase = "legacy-stream";
									   std::cout << "inspection progress: phase=" << progress_phase
												 << " tables=" << completed << '/' << total << std::endl;
								   })
							 : MultiwayBucketInspectionProgressCallback{},
			progress_interval);
		const auto hash_algorithm = report.hash_mode == MultiwayBucketInspectionHashMode::Legacy
			? "fnv1a64-stream-v1"
			: report.hash_mode == MultiwayBucketInspectionHashMode::Both
			? "fnv1a64-stream-v1+fnv1a64-tree-v1"
			: "fnv1a64-tree-v1";
		if (report.flop_tables == 0U || report.turn_tables == 0U || report.river_tables == 0U)
		{
			throw std::runtime_error("bucket artifact has incomplete street coverage");
		}
		if (report.flop_bucket_count != bucket_profile.flop_bucket_count || report.turn_bucket_count != bucket_profile.turn_bucket_count || report.river_bucket_count != bucket_profile.river_bucket_count)
			throw std::invalid_argument("bucket artifact profile does not match workflow configuration");
		const auto text = std::string("{\n  \"identity\": ") + std::to_string(report.identity.combined_hash) + ",\n  \"evidence\": " + serialize_multiway_evidence_header(make_evidence_header(MULTIWAY_BUCKET_INSPECTION_REPORT_SCHEMA_VERSION, expected_bucket_identity, workflow.fingerprint())) + ",\n  \"flop_tables\": " + std::to_string(report.flop_tables) + ",\n  \"turn_tables\": " + std::to_string(report.turn_tables) + ",\n  \"river_tables\": " + std::to_string(report.river_tables) + ",\n  \"flop_bucket_count\": " + std::to_string(report.flop_bucket_count) + ",\n  \"turn_bucket_count\": " + std::to_string(report.turn_bucket_count) + ",\n  \"river_bucket_count\": " + std::to_string(report.river_bucket_count) + ",\n  \"live_assignments\": " + std::to_string(report.live_assignments) + ",\n  \"payload_hash\": " + std::to_string(report.payload_hash) + ",\n  \"parallel_payload_hash\": " + std::to_string(report.parallel_payload_hash) + ",\n  \"hash_algorithm\": \"" + std::string(hash_algorithm) + "\"" + ",\n  \"effective_threads\": " + std::to_string(report.effective_threads) + ",\n  \"identity_matches\": " + (report.identity == expected_bucket_identity ? "true" : "false") + ",\n  \"payload_hash_matches\": " + (report.payload_hash != 0U ? "true" : "false") + "\n}\n";
		if (!authorized_report_path.empty())
		{
			if (!authorized_report_path.parent_path().empty())
				std::filesystem::create_directories(authorized_report_path.parent_path());
			const auto report_temporary = authorize_multiway_workflow_path(
				path_policy, authorized_report_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
			preflight_multiway_artifact({ authorized_report_path,
				report_temporary,
				{},
				make_multiway_model_identity(workflow.model),
				1U,
				4096U,
				4096U,
				0U,
				0U });
			std::ofstream output(report_temporary, std::ios::binary | std::ios::trunc);
			if (!output)
				throw std::runtime_error("cannot open inspection report");
			output << text;
			output.close();
			texas::core::publish_atomic_replace(report_temporary, authorized_report_path, "cannot publish inspection report");
		}
		std::cout << "flop_tables=" << report.flop_tables << "\n"
				  << "turn_tables=" << report.turn_tables << "\n"
				  << "river_tables=" << report.river_tables << "\n"
				  << "bucket_counts=" << report.flop_bucket_count << '/' << report.turn_bucket_count << '/' << report.river_bucket_count << "\n"
				  << "live_assignments=" << report.live_assignments << "\n"
				  << "payload_hash=" << report.payload_hash << "\n"
				  << "parallel_payload_hash=" << report.parallel_payload_hash << "\n"
				  << "effective_threads=" << report.effective_threads << "\n";
		return EXIT_SUCCESS;
	}

#pragma pack(push, 8)
	struct MultiwayDiagnosticProgress
	{
		texas::solver::multiway::MultiwayDiagnosticJournal* journal = nullptr;
		texas::solver::multiway::MultiwayBlueprintTrainingSession* session = nullptr;
		texas::solver::multiway::MultiwayExternalStorageTelemetry previous{};
		std::uint64_t starting_batch = 0U;
		std::uint64_t worker_active = 0U;
		std::uint64_t admission = 0U;
		std::uint64_t merge = 0U;
		std::uint64_t elapsed = 0U;
		std::uint64_t checkpoint_wall_nanoseconds = 0U;
		std::uint64_t previous_monitor_nanoseconds = 0U;
		std::uint64_t publication_monitor_nanoseconds = 0U;
		std::uint64_t next_workflow_batch = 0U;
		bool profile_external_row_lookups = false;
		bool profile_external_row_lookup_detail = false;
	};
#pragma pack(pop)

	void record_component_publication(void* context, std::uint32_t component,
		std::uint64_t generation, std::uint64_t component_batch, std::uint64_t records)
	{
		auto& diagnostic = *static_cast<MultiwayDiagnosticProgress*>(context);
		const auto started = std::chrono::steady_clock::now();
		std::ostringstream out;
		out << "{\"event\":\"component_publication\",\"workflow_batch\":" << diagnostic.next_workflow_batch
			<< ",\"component\":" << component << ",\"component_generation\":" << generation
			<< ",\"component_batch\":" << component_batch << ",\"records\":" << records
			<< ",\"aggregate_committed\":false}";
		diagnostic.journal->append(out.str());
		diagnostic.publication_monitor_nanoseconds = texas::solver::multiway::multiway_memory_saturating_add(
			diagnostic.publication_monitor_nanoseconds, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count()));
	}

	std::uint64_t diagnostic_delta(std::uint64_t value, std::uint64_t previous)
	{
		return value >= previous ? value - previous : value;
	}

	template <std::size_t Count>
	void write_lookup_size_bins(std::ostream& out, const char* name,
		const std::array<std::uint64_t, Count>& opens,
		const std::array<std::uint64_t, Count>& previous_opens,
		const std::array<std::uint64_t, Count>& searches,
		const std::array<std::uint64_t, Count>& previous_searches,
		const std::array<std::uint64_t, Count>& reads,
		const std::array<std::uint64_t, Count>& previous_reads,
		const std::array<std::uint64_t, Count>& skips,
		const std::array<std::uint64_t, Count>& previous_skips,
		const std::array<std::uint64_t, Count>& hits,
		const std::array<std::uint64_t, Count>& previous_hits,
		const std::array<std::uint64_t, Count>& misses,
		const std::array<std::uint64_t, Count>& previous_misses,
		const std::array<std::uint64_t, Count>& advanced,
		const std::array<std::uint64_t, Count>& previous_advanced)
	{
		constexpr std::array<std::uint64_t, 4U> kUpperBounds = { 1'024U, 16'384U, 262'144U, 0U };
		out << ",\"" << name << "\":[";
		for (std::size_t index = 0U; index < Count; ++index)
		{
			if (index != 0U)
				out << ',';
			out << "{\"min_records\":" << (index == 0U ? 1U : kUpperBounds[index - 1U] + 1U)
				<< ",\"max_records\":";
			if (kUpperBounds[index] == 0U)
				out << "null";
			else
				out << kUpperBounds[index];
			out << ",\"run_searches\":" << diagnostic_delta(searches[index], previous_searches[index])
				<< ",\"index_opens\":" << diagnostic_delta(opens[index], previous_opens[index])
				<< ",\"index_reads\":" << diagnostic_delta(reads[index], previous_reads[index])
				<< ",\"range_skips\":" << diagnostic_delta(skips[index], previous_skips[index])
				<< ",\"search_hits\":" << diagnostic_delta(hits[index], previous_hits[index])
				<< ",\"search_misses\":" << diagnostic_delta(misses[index], previous_misses[index])
				<< ",\"entries_advanced\":" << diagnostic_delta(advanced[index], previous_advanced[index]) << '}';
		}
		out << ']';
	}

	void write_compaction_diagnostic_events(std::ostream& out,
		const texas::solver::multiway::MultiwayExternalStorageStats& now,
		const texas::solver::multiway::MultiwayExternalStorageStats& previous)
	{
		const auto delta = diagnostic_delta(now.compaction_detail_event_sequence,
			previous.compaction_detail_event_sequence);
		const auto count = std::min<std::uint64_t>(delta, now.compaction_detail_events.size());
		const auto first = now.compaction_detail_event_sequence - count + 1U;
		out << ",\"compaction_detail_event_count\":" << delta
			<< ",\"compaction_detail_event_history_missing\":" << (delta - count)
			<< ",\"compaction_detail_events\":[";
		bool first_event = true;
		for (auto sequence = first; count != 0U && sequence <= now.compaction_detail_event_sequence; ++sequence)
		{
			const auto& event = now.compaction_detail_events[
				(static_cast<std::size_t>(sequence) - 1U) % now.compaction_detail_events.size()];
			if (event.sequence != sequence)
				continue;
			if (!first_event)
				out << ',';
			first_event = false;
			out << "{\"sequence\":" << event.sequence
				<< ",\"output_generation\":" << event.output_generation
				<< ",\"input_run_count\":" << event.input_run_count
				<< ",\"input_generation_count\":" << event.input_generation_count
				<< ",\"input_generations_overflow\":" << event.input_generations_overflow
				<< ",\"input_generations\":[";
			for (std::size_t index = 0U; index < event.input_generation_count; ++index)
			{
				if (index != 0U)
					out << ',';
				out << event.input_generations[index];
			}
			out << "],\"input_generation_hash\":" << event.input_generation_hash
				<< ",\"input_record_count\":" << event.input_record_count
				<< ",\"output_record_count\":" << event.output_record_count
				<< ",\"input_data_bytes\":" << event.input_data_bytes
				<< ",\"input_index_bytes\":" << event.input_index_bytes
				<< ",\"accounted_read_bytes\":" << event.accounted_read_bytes
				<< ",\"output_bytes\":" << event.output_bytes
				<< ",\"previous_output_generation\":" << event.previous_output_generation
				<< ",\"includes_previous_output\":" << event.includes_previous_output
				<< ",\"select_inputs_ns\":" << event.select_inputs_nanoseconds
				<< ",\"preflight_ns\":" << event.preflight_nanoseconds
				<< ",\"merge_write_ns\":" << event.merge_write_nanoseconds
				<< ",\"publish_reclaim_ns\":" << event.publish_reclaim_nanoseconds << '}';
		}
		out << ']';
	}

	void write_component_diagnostics(std::ostream& out,
		const texas::solver::multiway::MultiwayExternalStorageStats& now,
		const texas::solver::multiway::MultiwayExternalStorageStats& previous)
	{
		out << "{\"runs\":" << now.run_count
			<< ",\"lookups\":" << diagnostic_delta(now.lookups, previous.lookups)
			<< ",\"publications\":" << diagnostic_delta(now.publications, previous.publications)
			<< ",\"published_records\":" << diagnostic_delta(now.published_records, previous.published_records)
			<< ",\"manifest_bytes\":" << diagnostic_delta(now.manifest_bytes_written, previous.manifest_bytes_written)
			<< ",\"commit_ns\":" << diagnostic_delta(now.commit_nanoseconds, previous.commit_nanoseconds)
			<< ",\"compactions\":" << diagnostic_delta(now.compactions, previous.compactions)
			<< ",\"compaction_ns\":" << diagnostic_delta(now.compaction_nanoseconds, previous.compaction_nanoseconds)
			<< ",\"compaction_read_bytes\":" << diagnostic_delta(now.compaction_read_bytes, previous.compaction_read_bytes)
			<< ",\"compaction_written_bytes\":" << diagnostic_delta(now.compaction_written_bytes, previous.compaction_written_bytes)
			<< ",\"cache_hits\":" << diagnostic_delta(now.cache_hits, previous.cache_hits)
			<< ",\"positive_cache_hits\":" << diagnostic_delta(now.positive_cache_hits, previous.positive_cache_hits)
			<< ",\"negative_cache_hits\":" << diagnostic_delta(now.negative_cache_hits, previous.negative_cache_hits)
			<< ",\"cache_misses\":" << diagnostic_delta(now.cache_misses, previous.cache_misses)
			<< ",\"cache_evictions\":" << diagnostic_delta(now.cache_evictions, previous.cache_evictions)
			<< ",\"disk_reads\":" << diagnostic_delta(now.disk_reads, previous.disk_reads)
			<< ",\"page_cache_hits\":" << diagnostic_delta(now.page_cache_hits, previous.page_cache_hits)
			<< ",\"page_cache_misses\":" << diagnostic_delta(now.page_cache_misses, previous.page_cache_misses)
			<< ",\"page_cache_evictions\":" << diagnostic_delta(now.page_cache_evictions, previous.page_cache_evictions)
			<< ",\"run_checks\":" << diagnostic_delta(now.run_checks, previous.run_checks)
			<< ",\"read_ns\":" << diagnostic_delta(now.read_nanoseconds, previous.read_nanoseconds)
			<< ",\"lookup_ns\":" << diagnostic_delta(now.lookup_nanoseconds, previous.lookup_nanoseconds)
			<< ",\"lookup_detail\":{";
		out << "\"scalar_calls\":" << diagnostic_delta(now.row_lookup_detail_calls, previous.row_lookup_detail_calls)
			<< ",\"scalar_cache_hits\":" << diagnostic_delta(now.row_scalar_cache_hits, previous.row_scalar_cache_hits)
			<< ",\"scalar_positive_cache_hits\":" << diagnostic_delta(now.row_scalar_positive_cache_hits, previous.row_scalar_positive_cache_hits)
			<< ",\"scalar_negative_cache_hits\":" << diagnostic_delta(now.row_scalar_negative_cache_hits, previous.row_scalar_negative_cache_hits)
			<< ",\"scalar_cache_misses\":" << diagnostic_delta(now.row_scalar_cache_misses, previous.row_scalar_cache_misses)
			<< ",\"scalar_search_hits\":" << diagnostic_delta(now.row_scalar_search_hits, previous.row_scalar_search_hits)
			<< ",\"scalar_search_misses\":" << diagnostic_delta(now.row_scalar_search_misses, previous.row_scalar_search_misses)
			<< ",\"scalar_membership_misses\":" << diagnostic_delta(now.row_scalar_membership_misses, previous.row_scalar_membership_misses);
		write_lookup_size_bins(out, "scalar_size_bins", now.row_scalar_index_opens_by_size,
			previous.row_scalar_index_opens_by_size, now.row_scalar_index_opens_by_size,
			previous.row_scalar_index_opens_by_size, now.row_scalar_index_reads_by_size,
			previous.row_scalar_index_reads_by_size, now.row_scalar_range_skips_by_size,
			previous.row_scalar_range_skips_by_size, now.row_scalar_index_hits_by_size,
			previous.row_scalar_index_hits_by_size, now.row_scalar_index_misses_by_size,
			previous.row_scalar_index_misses_by_size,
			std::array<std::uint64_t, 4U>{}, std::array<std::uint64_t, 4U>{});
		out << ",\"bulk_calls\":" << diagnostic_delta(now.row_bulk_lookup_calls, previous.row_bulk_lookup_calls)
			<< ",\"bulk_keys\":" << diagnostic_delta(now.row_bulk_lookup_keys, previous.row_bulk_lookup_keys)
			<< ",\"bulk_cache_hits\":" << diagnostic_delta(now.row_bulk_cache_hits, previous.row_bulk_cache_hits)
			<< ",\"bulk_positive_cache_hits\":" << diagnostic_delta(now.row_bulk_positive_cache_hits, previous.row_bulk_positive_cache_hits)
			<< ",\"bulk_negative_cache_hits\":" << diagnostic_delta(now.row_bulk_negative_cache_hits, previous.row_bulk_negative_cache_hits)
			<< ",\"bulk_cache_misses\":" << diagnostic_delta(now.row_bulk_cache_misses, previous.row_bulk_cache_misses)
			<< ",\"bulk_search_hits\":" << diagnostic_delta(now.row_bulk_search_hits, previous.row_bulk_search_hits)
			<< ",\"bulk_search_misses\":" << diagnostic_delta(now.row_bulk_search_misses, previous.row_bulk_search_misses)
			<< ",\"bulk_membership_misses\":" << diagnostic_delta(now.row_bulk_membership_misses, previous.row_bulk_membership_misses)
			<< ",\"bulk_run_checks\":" << diagnostic_delta(now.row_bulk_run_checks, previous.row_bulk_run_checks)
			<< ",\"bulk_range_skips\":" << diagnostic_delta(now.row_bulk_range_skips, previous.row_bulk_range_skips)
			<< ",\"bulk_index_opens\":" << diagnostic_delta(now.row_bulk_index_opens, previous.row_bulk_index_opens)
			<< ",\"bulk_index_chunk_reads\":" << diagnostic_delta(now.row_bulk_index_chunk_reads, previous.row_bulk_index_chunk_reads)
			<< ",\"bulk_index_bytes\":" << diagnostic_delta(now.row_bulk_index_bytes, previous.row_bulk_index_bytes)
			<< ",\"bulk_index_key_comparisons\":" << diagnostic_delta(now.row_bulk_index_key_comparisons, previous.row_bulk_index_key_comparisons)
			<< ",\"bulk_index_entries_advanced\":" << diagnostic_delta(now.row_bulk_index_entries_advanced, previous.row_bulk_index_entries_advanced)
			<< ",\"bulk_data_opens\":" << diagnostic_delta(now.row_bulk_data_opens, previous.row_bulk_data_opens)
			<< ",\"bulk_data_reads\":" << diagnostic_delta(now.row_bulk_data_reads, previous.row_bulk_data_reads)
			<< ",\"bulk_requested_read_bytes\":" << diagnostic_delta(now.row_bulk_requested_read_bytes, previous.row_bulk_requested_read_bytes);
		write_lookup_size_bins(out, "bulk_size_bins", now.row_bulk_index_opens_by_size,
			previous.row_bulk_index_opens_by_size, now.row_bulk_searched_runs_by_size,
			previous.row_bulk_searched_runs_by_size, now.row_bulk_index_reads_by_size,
			previous.row_bulk_index_reads_by_size, now.row_bulk_range_skips_by_size,
			previous.row_bulk_range_skips_by_size, now.row_bulk_search_hits_by_size,
			previous.row_bulk_search_hits_by_size, now.row_bulk_search_misses_by_size,
			previous.row_bulk_search_misses_by_size,
			now.row_bulk_entries_advanced_by_size, previous.row_bulk_entries_advanced_by_size);
		out << "}";
		write_compaction_diagnostic_events(out, now, previous);
		out << '}';
	}

	void write_batch_profile_stage(std::ostream& out, const char* name,
		const texas::solver::multiway::MultiwaySearchProfileSnapshot& profile,
		texas::solver::multiway::MultiwaySearchProfileStage stage)
	{
		const auto& checkpoint = profile.checkpoint(stage);
		out << ",\"" << name << "_inclusive_ns\":" << checkpoint.elapsed_nanoseconds
			<< ",\"" << name << "_calls\":" << checkpoint.calls;
	}

	void record_batch_diagnostics(const texas::solver::multiway::MultiwayBlueprintTrainingStatus& status,
		MultiwayDiagnosticProgress& diagnostic)
	{
		using namespace texas::solver::multiway;
		const auto started = std::chrono::steady_clock::now();
		const auto storage = diagnostic.session->external_storage_telemetry(false);
		const auto memory = capture_multiway_process_memory_snapshot();
		std::ostringstream out;
		out << "{\"event\":\"batch\",\"workflow_batch\":" << status.batches
			<< ",\"invocation_batch\":" << status.batches - diagnostic.starting_batch
			<< ",\"scheduled_trajectories\":" << status.last_batch_scheduled_trajectories
			<< ",\"attempted_trajectories\":" << status.last_batch_attempted_trajectories
			<< ",\"accepted_trajectories\":" << status.last_batch_accepted_trajectories
			<< ",\"discarded_trajectories\":" << status.last_batch_discarded_trajectories
			<< ",\"profile_external_row_lookups\":"
			<< (diagnostic.profile_external_row_lookups ? "true" : "false")
			<< ",\"row_lookup_detail_profiled\":"
			<< (diagnostic.profile_external_row_lookup_detail ? "true" : "false")
			<< ",\"row_lookup_detail_calls\":" << diagnostic_delta(storage.rows.row_lookup_detail_calls, diagnostic.previous.rows.row_lookup_detail_calls)
			<< ",\"external_row_index_opens\":" << diagnostic_delta(storage.rows.row_index_opens, diagnostic.previous.rows.row_index_opens)
			<< ",\"external_row_index_reads\":" << diagnostic_delta(storage.rows.row_index_reads, diagnostic.previous.rows.row_index_reads)
			<< ",\"external_row_run_range_skips\":" << diagnostic_delta(storage.rows.row_run_range_skips, diagnostic.previous.rows.row_run_range_skips)
			<< ",\"external_row_membership_misses\":" << diagnostic_delta(storage.rows.row_membership_misses, diagnostic.previous.rows.row_membership_misses)
			<< ",\"external_row_data_opens\":" << diagnostic_delta(storage.rows.row_data_opens, diagnostic.previous.rows.row_data_opens)
			<< ",\"external_row_data_reads\":" << diagnostic_delta(storage.rows.row_data_reads, diagnostic.previous.rows.row_data_reads)
			<< ",\"external_row_requested_read_bytes\":" << diagnostic_delta(storage.rows.row_requested_read_bytes, diagnostic.previous.rows.row_requested_read_bytes)
			<< ",\"external_row_index_open_nanoseconds\":" << diagnostic_delta(storage.rows.row_index_open_nanoseconds, diagnostic.previous.rows.row_index_open_nanoseconds)
			<< ",\"external_row_index_search_nanoseconds\":" << diagnostic_delta(storage.rows.row_index_search_nanoseconds, diagnostic.previous.rows.row_index_search_nanoseconds)
			<< ",\"external_row_data_open_nanoseconds\":" << diagnostic_delta(storage.rows.row_data_open_nanoseconds, diagnostic.previous.rows.row_data_open_nanoseconds)
			<< ",\"external_row_data_read_nanoseconds\":" << diagnostic_delta(storage.rows.row_data_read_nanoseconds, diagnostic.previous.rows.row_data_read_nanoseconds)
			<< ",\"storage_generation\":" << storage.training_generation
			<< ",\"store_committed_batch\":" << storage.committed_batch
			<< ",\"aggregate_commit_ns\":" << diagnostic_delta(storage.aggregate_commit_nanoseconds, diagnostic.previous.aggregate_commit_nanoseconds)
			<< ",\"worker_active_ns\":" << diagnostic_delta(status.worker_active_nanoseconds, diagnostic.worker_active)
			<< ",\"admission_ns\":" << diagnostic_delta(status.coordinator_admission_nanoseconds, diagnostic.admission)
			<< ",\"merge_ns\":" << diagnostic_delta(status.merge_nanoseconds, diagnostic.merge)
			<< ",\"elapsed_since_previous_batch_ns\":" << diagnostic_delta(status.elapsed_wall_nanoseconds, diagnostic.elapsed)
			<< ",\"batch_runner_ns\":" << status.last_batch_elapsed_nanoseconds
			<< ",\"runner_prepare_ns\":" << status.last_batch_prepare_phase_nanoseconds
			<< ",\"runner_dispatch_wait_ns\":" << status.last_batch_dispatch_wait_phase_nanoseconds
			<< ",\"runner_collect_ns\":" << status.last_batch_collect_phase_nanoseconds
			<< ",\"runner_validation_ns\":" << status.last_batch_validation_phase_nanoseconds
			<< ",\"runner_admission_ns\":" << status.last_batch_admission_phase_nanoseconds
			<< ",\"runner_merge_ns\":" << status.last_batch_merge_phase_nanoseconds
			<< ",\"runner_finalize_ns\":" << status.last_batch_finalize_phase_nanoseconds
			<< ",\"checkpoint_previous_batch_ns\":"
			<< diagnostic_delta(status.checkpoint_wall_nanoseconds, diagnostic.checkpoint_wall_nanoseconds)
			<< ",\"stage_profile_enabled\":" << (status.last_batch_profile.profiled() ? "true" : "false");
		write_batch_profile_stage(out, "bucket_lookup", status.last_batch_profile, MultiwaySearchProfileStage::RowLookup);
		write_batch_profile_stage(out, "action_menu_generation", status.last_batch_profile, MultiwaySearchProfileStage::ActionMenuGeneration);
		write_batch_profile_stage(out, "public_graph_admission", status.last_batch_profile, MultiwaySearchProfileStage::PublicGraphAdmission);
		write_batch_profile_stage(out, "delta_merge", status.last_batch_profile, MultiwaySearchProfileStage::DeltaMerge);
		out
			<< ",\"estimated_working_set_peak_bytes\":" << status.memory_ledger.estimated_working_set_peak_bytes
			<< ",\"estimated_private_peak_bytes\":" << status.memory_ledger.estimated_private_peak_bytes
			<< ",\"working_set_bytes\":";
		if (memory.current_working_set_available)
			out << memory.current_working_set_bytes;
		else
			out << "null";
		out << ",\"peak_working_set_bytes\":";
		if (memory.peak_working_set_available)
			out << memory.peak_working_set_bytes;
		else
			out << "null";
		out << ",\"private_committed_bytes\":";
		if (memory.private_committed_available)
			out << memory.private_committed_bytes;
		else
			out << "null";
		out << ",\"previous_monitor_ns\":" << diagnostic.previous_monitor_nanoseconds
			<< ",\"publication_monitor_ns\":" << diagnostic.publication_monitor_nanoseconds
			<< ",\"catalog\":";
		write_component_diagnostics(out, storage.catalog, diagnostic.previous.catalog);
		out << ",\"rows\":";
		write_component_diagnostics(out, storage.rows, diagnostic.previous.rows);
		out << ",\"pages\":";
		write_component_diagnostics(out, storage.pages, diagnostic.previous.pages);
		out << '}';
		diagnostic.journal->append(out.str());
		diagnostic.previous = storage;
		diagnostic.worker_active = status.worker_active_nanoseconds;
		diagnostic.admission = status.coordinator_admission_nanoseconds;
		diagnostic.merge = status.merge_nanoseconds;
		diagnostic.elapsed = status.elapsed_wall_nanoseconds;
		diagnostic.checkpoint_wall_nanoseconds = status.checkpoint_wall_nanoseconds;
		diagnostic.publication_monitor_nanoseconds = 0U;
		diagnostic.next_workflow_batch = texas::solver::multiway::multiway_memory_saturating_add(status.batches, 1U);
		diagnostic.previous_monitor_nanoseconds = static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
	}

#pragma pack(push, 8)
	struct MultiwayTrainingProgressContext
	{
		bool enabled = true;
		bool show_memory = false;
		bool show_speed = false;
		std::uint64_t interval = 1U;
		std::uint64_t starting_batches = 0U;
		std::uint64_t requested_batches = 0U;
		std::uint32_t effective_workers = 0U;
		texas::logging::Progress* live_progress = nullptr;
		std::uint64_t starting_trajectories = 0U;
		std::uint64_t last_reported_trajectories = 0U;
		std::chrono::steady_clock::time_point started_at{};
		std::chrono::steady_clock::time_point last_reported_at{};
		MultiwayDiagnosticProgress* diagnostic = nullptr;
	};
#pragma pack(pop)

	void report_multiway_training_progress(
		const texas::solver::multiway::MultiwayBlueprintTrainingStatus& status,
		void* context)
	{
		auto& progress = *static_cast<MultiwayTrainingProgressContext*>(context);
		if (progress.diagnostic != nullptr)
			record_batch_diagnostics(status, *progress.diagnostic);
		if (!progress.enabled || progress.interval == 0U || status.batches < progress.starting_batches)
			return;
		const auto completed_batches = status.batches - progress.starting_batches;
		if (completed_batches == 0U || (completed_batches % progress.interval != 0U && completed_batches != progress.requested_batches))
			return;
		const auto now = std::chrono::steady_clock::now();
		double overall_rate = 0.0;
		const auto line = std::string("training progress: batches_completed=") + std::to_string(completed_batches) + "/" + std::to_string(progress.requested_batches) + " trajectories=" + std::to_string(status.trajectories) + " discarded=" + std::to_string(status.discarded_trajectories) + " effective_workers=" + std::to_string(progress.effective_workers);
		auto output_line = line;
		if (progress.show_memory)
		{
			if (status.process_rss_available)
			{
				output_line += " working_set_current_bytes=" + std::to_string(status.current_process_rss_bytes) + " working_set_peak_bytes=" + std::to_string(status.peak_process_rss_bytes) + " working_set_gate_bytes=" + std::to_string(status.working_set_gate_config.hard_limit_bytes);
			}
			else
			{
				output_line += " working_set=unavailable";
			}
		}
		if (progress.show_speed)
		{
			const auto interval_seconds = std::chrono::duration<double>(now - progress.last_reported_at).count();
			const auto overall_seconds = std::chrono::duration<double>(now - progress.started_at).count();
			const auto interval_trajectories = status.trajectories - progress.last_reported_trajectories;
			const auto overall_trajectories = status.trajectories - progress.starting_trajectories;
			if (interval_seconds > 0.0)
				output_line += " interval_trajectories_per_second=" + std::to_string(static_cast<double>(interval_trajectories) / interval_seconds);
			if (overall_seconds > 0.0)
			{
				output_line += " overall_trajectories_per_second=" + std::to_string(static_cast<double>(overall_trajectories) / overall_seconds);
				overall_rate = static_cast<double>(overall_trajectories) / overall_seconds;
			}
			progress.last_reported_trajectories = status.trajectories;
			progress.last_reported_at = now;
		}
		if (progress.live_progress != nullptr)
		{
			progress.live_progress->update(completed_batches)
				.field("trajectories", status.trajectories)
				.field("workers", progress.effective_workers);
			if (overall_rate > 0.0)
				progress.live_progress->rate(overall_rate);
		}
		texas::logging::write_training_audit(output_line);
	}

	int run_train(const std::filesystem::path& config_path, std::filesystem::path input_path,
		std::filesystem::path output_path, std::uint64_t batches,
		bool batches_specified,
		std::filesystem::path report_path,
		std::filesystem::path checkpoint_dir,
		std::filesystem::path resume_path,
		std::filesystem::path external_storage_snapshot_directory,
		std::uint32_t worker_override,
		bool pin_workers,
		bool progress_enabled,
		std::uint64_t progress_interval,
		bool progress_memory,
		bool progress_speed,
		texas::solver::multiway::MultiwaySchedulerMode scheduler_mode,
		bool scheduler_specified,
		std::uint32_t dynamic_chunk_size,
		bool dynamic_chunk_size_specified,
		bool authorize_50m_stage,
		bool profile_external_export,
		bool pb12_targeted_coverage,
		bool pb12_coverage_only,
		bool enforce_pb12_disk_amplification_bound)
	{
		using namespace texas;
		using namespace texas::solver::multiway;
		const auto wrapper_started_at = std::chrono::steady_clock::now();
		const auto wrapper_elapsed_nanoseconds = [&wrapper_started_at]() noexcept {
			return static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - wrapper_started_at)
					.count());
		};
		MultiwayProcessMemorySnapshotCollection process_memory_snapshots;
		if (!process_memory_snapshots.record_current(MultiwayMemoryPhase::ProcessStart))
			throw std::logic_error("multiway process memory snapshot phase order is invalid");
		MultiwayMemorySubsystemSnapshotCollection memory_subsystem_snapshots;
		if (!memory_subsystem_snapshots.record(MultiwayMemoryPhase::ProcessStart, {}))
			throw std::logic_error("multiway subsystem memory snapshot phase order is invalid");
		TEXASSOLVER_TRACY_SET_THREAD_NAME("mw.train.main");
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.train.run");
		std::cout << "training starting: config=" << config_path.string() << std::endl;
		auto workflow = load_multiway_workflow_config(config_path);
		if (enforce_pb12_disk_amplification_bound && workflow.storage_backend != "ExternalCompactInt32")
			throw std::invalid_argument("--pb12-disk-amplification-bound requires external storage");
		if (pb12_coverage_only)
		{
			if (batches_specified && batches != 0U)
				throw std::invalid_argument("--pb12-coverage-only requires zero batches");
			if (!resume_path.empty())
				throw std::invalid_argument("--pb12-coverage-only cannot resume a checkpoint");
			pb12_targeted_coverage = true;
			batches = 0U;
			batches_specified = true;
		}
		const auto effective_scheduler_mode = scheduler_specified ? scheduler_mode : workflow.scheduler_mode;
		const auto effective_dynamic_chunk_size = dynamic_chunk_size_specified ? dynamic_chunk_size : workflow.dynamic_chunk_size;
		if (input_path.empty())
			input_path = workflow.training_input_path;
		if (output_path.empty())
			output_path = workflow.training_output_path;
		if (report_path.empty())
			report_path = workflow.training_report_path;
		if (checkpoint_dir.empty())
			checkpoint_dir = workflow.training_checkpoint_dir;
		if (!batches_specified)
			batches = workflow.training_batches;
		if (worker_override == 0U)
			worker_override = workflow.training_worker_count;
		if ((batches == 0U && resume_path.empty() && !pb12_coverage_only) || input_path.empty() || output_path.empty())
			throw std::invalid_argument("train requires input_path, output_path, and batches; zero batches require --resume");
		const auto path_policy = make_default_multiway_workflow_path_policy();
		input_path = authorize_multiway_workflow_path(
			path_policy, input_path, MultiwayWorkflowPathKind::InputFile);
		output_path = authorize_multiway_workflow_path(
			path_policy, output_path, MultiwayWorkflowPathKind::OutputFile);
		if (report_path.empty())
			report_path = output_path.string() + ".json";
		report_path = authorize_multiway_workflow_path(
			path_policy, report_path, MultiwayWorkflowPathKind::OutputFile);
		if (!checkpoint_dir.empty())
			checkpoint_dir = authorize_multiway_workflow_path(
				path_policy, checkpoint_dir, MultiwayWorkflowPathKind::OutputDirectory);
		if (!resume_path.empty())
			resume_path = authorize_multiway_workflow_path(
				path_policy, resume_path, MultiwayWorkflowPathKind::InputFile);
		if (workflow.storage_backend == "ExternalCompactInt32")
			workflow.storage_directory = authorize_multiway_workflow_path(
				path_policy, workflow.storage_directory, MultiwayWorkflowPathKind::OutputDirectory);
		if (pb12_coverage_only)
		{
			std::error_code store_error;
			if (std::filesystem::exists(workflow.storage_directory, store_error) || store_error)
				throw std::invalid_argument("--pb12-coverage-only requires a fresh External storage directory");
		}
		if (!external_storage_snapshot_directory.empty())
		{
			if (workflow.storage_backend != "ExternalCompactInt32" || !batches_specified || batches != 0U || resume_path.empty())
				throw std::invalid_argument("External storage snapshots require --batches 0 and --resume with ExternalCompactInt32");
			workflow.identity_storage_directory = workflow.storage_directory;
			external_storage_snapshot_directory = authorize_multiway_workflow_path(
				path_policy, external_storage_snapshot_directory, MultiwayWorkflowPathKind::OutputDirectory);
			if (!std::filesystem::is_directory(external_storage_snapshot_directory) || !std::filesystem::exists(external_storage_snapshot_directory / "TRAINING_CURRENT") || !std::filesystem::exists(external_storage_snapshot_directory / "catalog" / "CURRENT") || !std::filesystem::exists(external_storage_snapshot_directory / "rows" / "CURRENT") || !std::filesystem::exists(external_storage_snapshot_directory / "pages" / "CURRENT"))
				throw std::invalid_argument("External storage snapshot is missing a committed generation pointer");
			for (const auto* journal : { "TRAINING_BATCH.wal", "TRAINING_BATCH.tmp",
					 "CHECKPOINT_RESTORE.wal", "CHECKPOINT_RESTORE.wal.tmp", "TRAINING_CURRENT.tmp",
					 "CHECKPOINT_TRAINING_ROLLBACK.tmp", "CATALOG_CURRENT.previous",
					 "ROWS_CURRENT.previous", "PAGES_CURRENT.previous",
					 "CHECKPOINT_CATALOG.previous", "CHECKPOINT_ROWS.previous",
					 "CHECKPOINT_PAGES.previous", "CHECKPOINT_TRAINING.previous" })
				if (std::filesystem::exists(external_storage_snapshot_directory / journal))
					throw std::invalid_argument("External storage snapshot contains unfinished transaction state");
			for (const auto* component : { "catalog", "rows", "pages" })
			{
				const auto component_directory = external_storage_snapshot_directory / component;
				for (const auto* journal : { "BATCH.wal", "CURRENT.tmp", "CURRENT.restore.tmp",
						 "CHECKPOINT_CURRENT.tmp", "CHECKPOINT_ROLLBACK.tmp" })
					if (std::filesystem::exists(component_directory / journal))
						throw std::invalid_argument("External storage snapshot contains unfinished component transaction state");
				for (const auto& entry : std::filesystem::directory_iterator(component_directory))
				{
					const auto name = entry.path().filename().string();
					if (name.rfind("CHECKPOINT_", 0U) == 0U && name.size() >= 18U && name.substr(name.size() - 8U) == ".PIN.tmp")
						throw std::invalid_argument("External storage snapshot contains an unfinished checkpoint pin");
				}
			}
			workflow.storage_directory = std::move(external_storage_snapshot_directory);
		}
		std::uint64_t external_storage_disk_preflight_bytes = 0U;
		if (input_path == output_path || input_path == report_path || output_path == report_path)
			throw std::invalid_argument("training input and output paths must be distinct");
		const auto log_candidate = workflow.training_log_path.empty()
			? std::filesystem::path(report_path.string() + ".log")
			: workflow.training_log_path;
		const auto log_path = authorize_multiway_workflow_path(
			path_policy, log_candidate, MultiwayWorkflowPathKind::AppendFile);
		if (log_path == input_path || log_path == output_path || log_path == report_path)
			throw std::invalid_argument("training log path aliases a training artifact");
		auto checkpoint_output_policy = path_policy;
		checkpoint_output_policy.allow_output_overwrite = true;
		const auto checkpoint_path = checkpoint_dir.empty()
			? (resume_path.empty() ? std::filesystem::path{} : resume_path)
			: authorize_multiway_workflow_path(
				  checkpoint_output_policy, checkpoint_dir / "latest.bin", MultiwayWorkflowPathKind::OutputFile);
		if (batches == 0U && !resume_path.empty() && (checkpoint_path.empty() || checkpoint_path == resume_path))
			throw std::invalid_argument("checkpoint-only resume requires a distinct checkpoint output path");
		if (!checkpoint_path.empty() && (checkpoint_path == input_path || checkpoint_path == output_path || checkpoint_path == report_path || checkpoint_path == log_path))
			throw std::invalid_argument("training checkpoint path aliases a training artifact");
		if (!resume_path.empty() && (resume_path == input_path || resume_path == output_path || resume_path == report_path || resume_path == log_path))
			throw std::invalid_argument("training resume path aliases a non-checkpoint artifact");
		if (workflow.storage_backend == "ExternalCompactInt32")
		{
			const auto overlaps = [](const std::filesystem::path& left,
									  const std::filesystem::path& right) {
				const auto within = [](const std::filesystem::path& parent,
										const std::filesystem::path& child) {
					const auto relative = child.lexically_relative(parent);
					if (relative.empty())
						return child == parent;
					return *relative.begin() != "..";
				};
				return within(left, right) || within(right, left);
			};
			for (const auto& artifact : { input_path, output_path, report_path, log_path,
					 checkpoint_path, resume_path })
				if (!artifact.empty() && overlaps(workflow.storage_directory, artifact))
					throw std::invalid_argument("external storage path aliases a training artifact");
			if (!workflow.identity_storage_directory.empty())
			{
				if (overlaps(workflow.identity_storage_directory, workflow.storage_directory))
					throw std::invalid_argument("External storage snapshot overlaps its source store");
				std::error_code isolation_error;
				if (!std::filesystem::is_directory(workflow.identity_storage_directory, isolation_error) || isolation_error)
					throw std::invalid_argument("External storage snapshot source is unavailable");
				const auto source_canonical = std::filesystem::weakly_canonical(
					workflow.identity_storage_directory, isolation_error);
				if (isolation_error)
					throw std::invalid_argument("External storage snapshot source cannot be canonicalized");
				const auto snapshot_canonical = std::filesystem::weakly_canonical(
					workflow.storage_directory, isolation_error);
				if (isolation_error || overlaps(source_canonical, snapshot_canonical))
					throw std::invalid_argument("External storage snapshot is not path-isolated from its source");
				for (const auto& artifact : { input_path, output_path, report_path, log_path,
						 checkpoint_path, resume_path })
					if (!artifact.empty() && overlaps(workflow.identity_storage_directory, artifact))
						throw std::invalid_argument("external storage source path aliases a training artifact");
			}
			std::error_code space_error;
			const auto space_path = std::filesystem::exists(workflow.storage_directory, space_error)
				? workflow.storage_directory
				: workflow.storage_directory.parent_path();
			const auto space = space_error ? std::filesystem::space_info{} : std::filesystem::space(space_path, space_error);
			if (space_error)
				throw std::runtime_error("external storage disk telemetry is unavailable");
			const auto compaction_overlap = workflow.compaction_scratch_bytes > std::numeric_limits<std::uint64_t>::max() / 2U
				? std::numeric_limits<std::uint64_t>::max()
				: 2U * workflow.compaction_scratch_bytes;
			auto required_storage_bytes = workflow.disk_space_requirement_bytes;
			const auto add_storage_requirement = [&required_storage_bytes](std::uint64_t value) {
				if (value > std::numeric_limits<std::uint64_t>::max() - required_storage_bytes)
					return false;
				required_storage_bytes += value;
				return true;
			};
			if (!add_storage_requirement(workflow.maximum_wal_bytes) || !add_storage_requirement(workflow.segment_target_bytes) || !add_storage_requirement(compaction_overlap) || !add_storage_requirement(workflow.disk_reserve_bytes) || space.available < required_storage_bytes)
				throw std::runtime_error("external storage disk preflight rejected: insufficient free space");
			external_storage_disk_preflight_bytes = required_storage_bytes;
			std::filesystem::create_directories(workflow.storage_directory);
		}
		const auto output_temporary = authorize_multiway_workflow_path(
			path_policy, output_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		const auto report_temporary = authorize_multiway_workflow_path(
			path_policy, report_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		const auto checkpoint_temporary = checkpoint_path.empty()
			? std::filesystem::path{}
			: authorize_multiway_workflow_path(
				  checkpoint_output_policy, checkpoint_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		(void)report_temporary;
		(void)checkpoint_temporary;
		if (!workflow.capacities_resolved())
			throw std::invalid_argument("train requires a sizing-frozen workflow configuration");
		const auto preflight_batches = batches == 0U ? 1U : batches;
		const auto resource_preflight = preflight_multiway_workflow(
			workflow, worker_override, preflight_batches);
		if (!resource_preflight.accepted)
			throw std::runtime_error(std::string("training resource preflight rejected: category=") + resource_preflight.rejected_category + "; " + resource_preflight.message + "; requested_trajectories=" + std::to_string(resource_preflight.requested_training_trajectories) + "; estimated_memory_bytes=" + std::to_string(resource_preflight.memory.estimate.total_bytes));
		const auto reaches_50m = [&](std::uint64_t starting_trajectories) {
			if (starting_trajectories >= 50'000'000U)
				return true;
			const auto remaining_trajectories = 50'000'000U - starting_trajectories;
			const auto full_batches = remaining_trajectories / workflow.trajectories_per_batch;
			return batches > full_batches || (batches == full_batches && remaining_trajectories % workflow.trajectories_per_batch == 0U);
		};
		if (resume_path.empty() && reaches_50m(0U) && !authorize_50m_stage)
			throw std::invalid_argument("50M qualification stage is gated; pass --authorize-50m after explicit approval");
		if (!texas::logging::configure_training_audit(log_path))
			throw std::runtime_error("cannot open training log");
		const auto log_line = [](const std::string& line) {
			TEXAS_LOG_INFO(Workflow, "{}", line);
			texas::logging::write_training_audit(line);
		};
		const auto binary = multiway_binary_provenance();
		const auto* run_checkout_commit = std::getenv("TEXASSOLVER_RUN_CHECKOUT_COMMIT");
		log_line("binary provenance: source_commit=" + std::string(binary.source_commit) + " dirty_state=" + std::string(binary.dirty_state) + " compiler=" + std::string(binary.compiler_identity) + " build_configuration=" + std::string(binary.build_configuration));
		log_line("run checkout identity: commit=" + std::string(run_checkout_commit == nullptr ? "unknown" : run_checkout_commit));
		log_line("training configured: input=" + input_path.string() + " output=" + output_path.string() + " batches=" + std::to_string(batches) + " threads=" + std::to_string(worker_override) + " scheduler=" + std::string(multiway_scheduler_mode_name(effective_scheduler_mode)) + " dynamic_chunk_size=" + std::to_string(effective_dynamic_chunk_size) + " placement_policy=" + std::string(multiway_worker_placement_policy_name(workflow.placement_policy)) + " pin_workers=" + (pin_workers ? "true" : "false"));
		if (!workflow.identity_storage_directory.empty())
			log_line("external storage snapshot: source_identity_directory=" + workflow.identity_storage_directory.string() + " runtime_directory=" + workflow.storage_directory.string());
		log_line("training initialization: validating resolved capacities");
		log_line("training initialization: loading bucket artifact");
		if (!process_memory_snapshots.record_current(MultiwayMemoryPhase::BeforeBucketMap))
			throw std::logic_error("multiway process memory snapshot phase order is invalid");
		if (!memory_subsystem_snapshots.record(MultiwayMemoryPhase::BeforeBucketMap, {}))
			throw std::logic_error("multiway subsystem memory snapshot phase order is invalid");
		const auto buckets = load_multiway_bucket_registry(input_path, &process_memory_snapshots);
		MultiwayBucketBaselineProfile bucket_profile;
		bucket_profile.feature_version = workflow.model.bucket_model_version;
		bucket_profile.flop_bucket_count = workflow.model.flop_bucket_count;
		bucket_profile.turn_bucket_count = workflow.model.turn_bucket_count;
		bucket_profile.river_bucket_count = workflow.model.river_bucket_count;
		const auto identity = make_multiway_model_identity(workflow.model);
		validate_multiway_bucket_registry_profile(buckets, identity, bucket_profile);
		if (!memory_subsystem_snapshots.record(
				MultiwayMemoryPhase::AfterBucketMapMetadata,
				capture_multiway_memory_subsystems(&buckets, nullptr, nullptr)))
			throw std::logic_error("multiway subsystem memory snapshot phase order is invalid");
		if (!memory_subsystem_snapshots.record(
				MultiwayMemoryPhase::AfterBucketAssignmentValidation,
				capture_multiway_memory_subsystems(&buckets, nullptr, nullptr)))
			throw std::logic_error("multiway subsystem memory snapshot phase order is invalid");
		log_line("training initialization: bucket artifact loaded tables=" + std::to_string(buckets.tables().size()));
		log_line("training initialization: preparing output and model identity");
		if (!output_path.parent_path().empty())
			std::filesystem::create_directories(output_path.parent_path());
		const auto estimated_blueprint_bytes = estimate_full_blueprint_bytes(workflow);
		MultiwayExportPlanMemoryValues export_scratch_plan;
		export_scratch_plan.shape_count = 1U;
		export_scratch_plan.row_count = 1U;
		export_scratch_plan.action_count = MULTIWAY_MAX_ABSTRACTED_ACTIONS;
		export_scratch_plan.serialized_bytes = estimated_blueprint_bytes;
		export_scratch_plan.compact_direct_order = true;
		const auto export_scratch = make_multiway_export_scratch_estimate(
			export_scratch_plan, MultiwayExportProcessGateConfig{});
		const auto checkpoint_state_indexes = multiway_memory_saturating_capacity_bytes(
			static_cast<std::size_t>(workflow.maximum_public_states), 2U * sizeof(std::uint32_t));
		const auto checkpoint_row_indexes = multiway_memory_saturating_capacity_bytes(
			static_cast<std::size_t>(workflow.maximum_sparse_rows), sizeof(std::uint32_t));
		const auto checkpoint_scratch_bytes = multiway_memory_saturating_add(
			multiway_memory_saturating_add(checkpoint_state_indexes, checkpoint_row_indexes),
			MULTIWAY_DEFAULT_CHECKPOINT_WRITER_BUFFER_BYTES);
		const auto& memory_baseline = process_memory_snapshots.snapshots[process_memory_snapshots.count - 1U];
		const auto artifact_process_estimate = multiway_memory_saturating_add(
			memory_baseline.current_working_set_available ? memory_baseline.current_working_set_bytes : 0U,
			export_scratch.total_bytes);
		log_line("training initialization: running artifact preflight");
		preflight_multiway_artifact({ output_path,
			output_temporary,
			{},
			identity,
			1U,
			export_scratch.total_bytes,
			workflow.disk_space_requirement_bytes,
			artifact_process_estimate,
			workflow.process_memory_limit_bytes });
		log_line("training initialization: constructing training configuration");
		MultiwayBlueprintTrainingConfig config;
		config.blueprint = workflow.model;
		config.bucket_profile.flop_bucket_count = workflow.model.flop_bucket_count;
		config.bucket_profile.turn_bucket_count = workflow.model.turn_bucket_count;
		config.bucket_profile.river_bucket_count = workflow.model.river_bucket_count;
		config.rules = MultiwayGameRules::standard_6max();
		config.max_decision_depth = workflow.max_decision_depth;
		config.max_public_chance_depth = workflow.max_public_chance_depth;
		config.deterministic_seed = workflow.deterministic_seed;
		config.profile_search_stages = workflow.profile_search_stages;
		config.limits.seed = workflow.deterministic_seed;
		const auto workers = resource_preflight.workers;
		config.requested_worker_count = workers.requested;
		config.scheduler_mode = effective_scheduler_mode;
		config.dynamic_chunk_size = effective_dynamic_chunk_size;
		config.placement.policy = workflow.placement_policy;
		config.pin_workers = pin_workers;
		config.limits.worker_count = workers.effective;
		config.limits.trajectories_per_batch = static_cast<std::uint32_t>(workflow.trajectories_per_batch);
		config.limits.max_public_states = static_cast<std::size_t>(workflow.maximum_public_states);
		config.limits.max_sparse_rows = static_cast<std::size_t>(workflow.maximum_sparse_rows);
		config.limits.max_sparse_values = static_cast<std::size_t>(workflow.maximum_sparse_values);
		config.limits.max_regret_delta_entries_per_worker = static_cast<std::size_t>(workflow.resolved_regret_delta_capacity());
		config.limits.max_continuation_delta_entries_per_worker = static_cast<std::size_t>(workflow.resolved_continuation_delta_capacity());
		config.limits.max_discovery_public_states_per_worker = static_cast<std::size_t>(workflow.resolved_discovery_public_state_capacity());
		config.limits.max_discovery_rows_per_worker = static_cast<std::size_t>(workflow.resolved_discovery_row_capacity());
		config.limits.max_batches = preflight_batches;
		config.limits.storage_backend = workflow.storage_backend == "CompactInt32"
			? MultiwaySolverLimits::StorageBackend::CompactInt32
			: MultiwaySolverLimits::StorageBackend::ExternalCompactInt32;
		if (config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
		{
			apply_multiway_workflow_external_storage_config(workflow, config.limits);
			if (enforce_pb12_disk_amplification_bound)
				config.limits.external_storage.disk_amplification_limit = 3U;
		}
		if (workflow.process_memory_limit_bytes < 3U)
		{
			throw std::invalid_argument("training process memory limit is too small");
		}
		const auto operating_bytes = workflow.process_memory_limit_bytes - 1U;
		const auto warning_bytes = std::max<std::uint64_t>(
			1U, operating_bytes - operating_bytes / 5U);
		MultiwayMemoryInputs memory_inputs;
		log_line("training initialization: running memory preflight");
		if (!process_memory_snapshots.record_current(MultiwayMemoryPhase::BeforeMemoryPreflight))
			throw std::logic_error("multiway process memory snapshot phase order is invalid");
		if (!memory_subsystem_snapshots.record(
				MultiwayMemoryPhase::BeforeMemoryPreflight,
				capture_multiway_memory_subsystems(&buckets, nullptr, nullptr)))
			throw std::logic_error("multiway subsystem memory snapshot phase order is invalid");
		memory_inputs.existing_working_set_bytes = memory_baseline.current_working_set_available
			? memory_baseline.current_working_set_bytes
			: 0U;
		memory_inputs.existing_private_committed_bytes = memory_baseline.private_committed_available
			? memory_baseline.private_committed_bytes
			: 0U;
		memory_inputs.resident_baseline_bytes = memory_inputs.existing_working_set_bytes;
		memory_inputs.bucket_registry_bytes = buckets.owned_memory_bytes();
		memory_inputs.mapped_virtual_bytes = buckets.mapped_artifact_bytes();
		memory_inputs.mapped_bucket_artifact_bytes = memory_inputs.mapped_virtual_bytes;
		if (memory_baseline.file_resident_available)
		{
			const auto resident_mapped = std::min(
				memory_inputs.mapped_virtual_bytes, memory_baseline.file_resident_bytes);
			memory_inputs.mapped_resident_allowance_bytes = memory_inputs.mapped_virtual_bytes - resident_mapped;
		}
		memory_inputs.range_row_count = workflow.model.player_count;
		memory_inputs.range_entry_count = static_cast<std::uint64_t>(workflow.model.player_count) * core::CANONICAL_HOLE_COMBINATION_COUNT;
		memory_inputs.checkpoint_peak_bytes = checkpoint_scratch_bytes;
		memory_inputs.export_peak_bytes = export_scratch.total_bytes;
		memory_inputs.file_cache_allowance_bytes = estimated_blueprint_bytes;
		memory_inputs.disk_output_bytes = estimated_blueprint_bytes;
		if (config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
		{
			if (workflow.public_catalog_cache_bytes > std::numeric_limits<std::uint64_t>::max() - workflow.row_page_cache_bytes || workflow.maximum_wal_bytes > std::numeric_limits<std::uint64_t>::max() - workflow.compaction_scratch_bytes)
				throw std::length_error("external storage memory estimate overflows");
			memory_inputs.external_storage_cache_bytes = workflow.public_catalog_cache_bytes + workflow.row_page_cache_bytes;
			memory_inputs.external_storage_scratch_bytes = workflow.maximum_wal_bytes + workflow.compaction_scratch_bytes;
			memory_inputs.external_storage_disk_reserve_bytes = workflow.disk_reserve_bytes;
		}
		const auto memory_preflight = preflight_multiway_memory(
			config.limits,
			{ warning_bytes, workflow.process_memory_limit_bytes, operating_bytes },
			memory_inputs);
		const auto working_set_gate = evaluate_multiway_working_set_preflight(
			memory_preflight,
			{ workflow.process_working_set_limit_bytes,
				workflow.process_working_set_resident_allowance_bytes });
		if (working_set_gate.rejected())
		{
			throw std::runtime_error(std::string("training memory preflight rejected: abort_phase=preflight; ") + working_set_gate.message + "; rejected_category=" + working_set_gate.rejected_category + "; admission_stage=" + std::to_string(static_cast<unsigned>(working_set_gate.admission_stage)) + "; estimated_private_peak_bytes=" + std::to_string(memory_preflight.estimate.estimated_private_peak_bytes) + "; estimated_working_set_peak_bytes=" + std::to_string(memory_preflight.estimate.estimated_working_set_peak_bytes) + "; compared_working_set_bytes=" + std::to_string(working_set_gate.compared_working_set_bytes) + "; gate_bytes=" + std::to_string(working_set_gate.hard_limit_bytes));
		}
		config.memory_preflight_estimate_bytes = memory_preflight.estimate.total_bytes;
		config.memory_ledger = memory_preflight.estimate.ledger;
		config.process_memory_snapshots = process_memory_snapshots;
		config.memory_subsystem_snapshots = memory_subsystem_snapshots;
		config.working_set_monitor.gate = {
			workflow.process_working_set_limit_bytes,
			workflow.process_working_set_resident_allowance_bytes,
			MULTIWAY_COMPAT_PROCESS_WORKING_SET_LIMIT_BYTES
		};
		config.working_set_monitor.profile_external_export = profile_external_export;
		if (profile_external_export)
			config.working_set_monitor.export_progress_observer = &report_external_export_progress;
		config.working_set_monitor.system_memory_guard = {
			true, MULTIWAY_DEFAULT_SYSTEM_MEMORY_RESERVE_BYTES
		};
		config.working_set_monitor.export_gate.system = {
			true, MULTIWAY_DEFAULT_SYSTEM_MEMORY_RESERVE_BYTES
		};
		log_line("training workers requested=" + std::to_string(workers.requested) + " effective=" + std::to_string(workers.effective) + " memory_estimate_bytes=" + std::to_string(memory_preflight.estimate.total_bytes));
		log_line("system memory guard: minimum_available_physical_bytes=" + std::to_string(MULTIWAY_DEFAULT_SYSTEM_MEMORY_RESERVE_BYTES));
		log_line("training initialization: loading bucket artifact bytes=" + std::to_string(std::filesystem::file_size(input_path)));
		log_line("training initialization: constructing six-player uniform ranges");
		MultiwayPrivateConfig ranges;
		ranges.ranges.resize(6U);
		for (std::size_t seat = 0U; seat < ranges.ranges.size(); ++seat)
		{
			ranges.ranges[seat].reserve(core::CANONICAL_HOLE_COMBINATION_COUNT);
			for (core::CanonicalComboId id = 0U; id < core::CANONICAL_HOLE_COMBINATION_COUNT; ++id)
				ranges.ranges[seat].push_back({ core::canonical_combos().cards(id), 1.0 });
		}
		log_line("training initialization: constructing flop/preflop root");
		MultiwayActionAbstraction abstraction;
		const auto root = make_multiway_initial_blueprint_root(config.rules, std::move(ranges), abstraction,
			config.blueprint.action_abstraction_version, config.blueprint.terminal_model_version);
		log_line("training initialization: constructing training session and worker pool");
		std::optional<MultiwayExternalCheckpointManifest> external_resume;
		std::uint64_t external_restore_nanoseconds = 0U;
		std::uint64_t external_session_resume_nanoseconds = 0U;
		bool external_restore_profiled = false;
		const auto workflow_identity_hash = workflow.fingerprint();
		const auto storage_identity_hash = workflow.storage_backend == "ExternalCompactInt32"
			? workflow.external_storage_fingerprint()
			: 0U;
		if (!resume_path.empty() && config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
		{
			const auto identity = config.identity();
			const auto restore_started = profile_external_export ? std::chrono::steady_clock::now()
																 : std::chrono::steady_clock::time_point{};
			external_resume = restore_multiway_external_checkpoint(
				resume_path, workflow.storage_directory, identity.combined_hash,
				workflow_identity_hash, storage_identity_hash, config.schedule.identity(),
				workflow.synchronous_durability);
			if (profile_external_export)
			{
				external_restore_nanoseconds = static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - restore_started)
						.count());
				log_line("external checkpoint restore completed: duration_nanoseconds=" + std::to_string(external_restore_nanoseconds));
			}
		}
		const auto populate_storage_report = [&](MultiwayTrainingReport& report,
												 const MultiwayBlueprintTrainingSession* active_session) {
			report.storage_backend = workflow.storage_backend;
			report.checkpoint_schema_version = config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32 ? MULTIWAY_EXTERNAL_CHECKPOINT_SCHEMA : MULTIWAY_TRAINING_CHECKPOINT_ARTIFACT_SCHEMA_VERSION;
			if (config.limits.storage_backend != MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
				return;
			report.external_storage_disk_preflight_bytes = external_storage_disk_preflight_bytes;
			report.external_storage_identity_hash = storage_identity_hash;
			report.external_storage_cache_bytes = workflow.public_catalog_cache_bytes + workflow.row_page_cache_bytes;
			report.external_storage_wal_limit_bytes = workflow.maximum_wal_bytes;
			report.external_storage_compaction_scratch_bytes = workflow.compaction_scratch_bytes;
			report.external_storage_disk_reserve_bytes = workflow.disk_reserve_bytes;
			if (active_session != nullptr)
			{
				const auto telemetry = active_session->external_storage_telemetry();
				report.external_storage_counter_scope = "current_process";
				report.external_storage_cache_hits = telemetry.stats.cache_hits;
				report.external_storage_cache_misses = telemetry.stats.cache_misses;
				report.external_storage_cache_evictions = telemetry.stats.cache_evictions;
				report.row_lookup_detail_profiled = workflow.profile_external_row_lookup_detail;
				report.row_lookup_detail_calls = telemetry.rows.row_lookup_detail_calls;
				report.external_row_index_opens = telemetry.rows.row_index_opens;
				report.external_row_index_reads = telemetry.rows.row_index_reads;
				report.external_row_run_range_skips = telemetry.rows.row_run_range_skips;
				report.external_row_membership_misses = telemetry.rows.row_membership_misses;
				report.external_row_data_opens = telemetry.rows.row_data_opens;
				report.external_row_data_reads = telemetry.rows.row_data_reads;
				report.external_row_requested_read_bytes = telemetry.rows.row_requested_read_bytes;
				report.external_row_index_open_nanoseconds = telemetry.rows.row_index_open_nanoseconds;
				report.external_row_index_search_nanoseconds = telemetry.rows.row_index_search_nanoseconds;
				report.external_row_data_open_nanoseconds = telemetry.rows.row_data_open_nanoseconds;
				report.external_row_data_read_nanoseconds = telemetry.rows.row_data_read_nanoseconds;
				report.external_storage_page_cache_hits = telemetry.stats.page_cache_hits;
				report.external_storage_page_cache_misses = telemetry.stats.page_cache_misses;
				report.external_storage_page_cache_evictions = telemetry.stats.page_cache_evictions;
				report.external_storage_compaction_read_bytes = telemetry.stats.compaction_read_bytes;
				report.external_storage_compaction_written_bytes = telemetry.stats.compaction_written_bytes;
				report.external_storage_live_segment_bytes = telemetry.disk_usage.live_segment_bytes;
				report.external_storage_retained_segment_bytes = telemetry.disk_usage.retained_segment_bytes;
				if (telemetry.disk_usage.live_segment_bytes != 0U)
				{
					const auto live_bytes = static_cast<double>(telemetry.disk_usage.live_segment_bytes);
					report.external_storage_compaction_read_amplification =
						static_cast<double>(telemetry.stats.compaction_read_bytes) / live_bytes;
					report.external_storage_compaction_write_amplification =
						static_cast<double>(telemetry.stats.compaction_written_bytes) / live_bytes;
				}
			}
			if (external_resume.has_value())
			{
				report.external_checkpoint_restore_profiled = external_restore_profiled;
				report.external_checkpoint_restore_nanoseconds = external_restore_nanoseconds;
				report.external_checkpoint_session_resume_nanoseconds = external_session_resume_nanoseconds;
				report.external_checkpoint_generation = external_resume->generation.generation;
				for (const auto& component : external_resume->segments)
					report.external_checkpoint_segment_count = multiway_memory_saturating_add(
						report.external_checkpoint_segment_count,
						static_cast<std::uint64_t>(component.size()));
			}
		};
		const bool export_only_run = batches == 0U && (pb12_coverage_only || !resume_path.empty());
		if (export_only_run)
		{
			config.process_memory_snapshots.enabled = false;
			config.process_memory_snapshots.count = 0U;
			config.process_memory_snapshots.completed = false;
			config.memory_subsystem_snapshots.enabled = false;
			config.memory_subsystem_snapshots.count = 0U;
			config.memory_subsystem_snapshots.completed = false;
		}
		MultiwayBlueprintTrainingSession session(config, root, buckets);
		log_line("worker pool constructed: requested=" + std::to_string(workers.requested) + " effective=" + std::to_string(workers.effective));
		if (!resume_path.empty())
		{
			log_line("training initialization: loading checkpoint");
			if (external_resume.has_value())
			{
				const auto resume_started = profile_external_export ? std::chrono::steady_clock::now()
																	: std::chrono::steady_clock::time_point{};
				session.resume_from_external_checkpoint(*external_resume,
					workflow_identity_hash, storage_identity_hash);
				if (profile_external_export)
				{
					external_session_resume_nanoseconds = static_cast<std::uint64_t>(
						std::chrono::duration_cast<std::chrono::nanoseconds>(
							std::chrono::steady_clock::now() - resume_started)
							.count());
					external_restore_profiled = true;
					log_line("external checkpoint session resume completed: duration_nanoseconds=" + std::to_string(external_session_resume_nanoseconds));
				}
			}
			else
				session.resume_from_checkpoint(MultiwayTrainingCheckpointArtifacts::load_verified(
					resume_path, config.identity(), config.schedule.identity(), config.deterministic_seed));
		}
		if (pb12_targeted_coverage)
		{
			const auto admission = session.admit_pb12_targeted_coverage();
			log_line("PB-12 targeted coverage admitted: exact_keys="
				+ std::to_string(admission.target_states.size()));
		}
		if (!authorize_50m_stage && reaches_50m(session.status().trajectories))
			throw std::invalid_argument("50M qualification stage is gated; pass --authorize-50m after explicit approval");
		std::unique_ptr<MultiwayDiagnosticJournal> diagnostic_journal;
		MultiwayDiagnosticProgress diagnostic{};
		if (config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
		{
			auto candidate = log_path;
			candidate += ".diagnostics." + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".jsonl";
			const auto diagnostic_path = authorize_multiway_workflow_path(
				path_policy, candidate, MultiwayWorkflowPathKind::OutputFile);
			diagnostic_journal = std::make_unique<MultiwayDiagnosticJournal>(diagnostic_path);
			std::cerr << "external diagnostic journal: " << diagnostic_path.string() << '\n';
			diagnostic.journal = diagnostic_journal.get();
			diagnostic.session = &session;
			diagnostic.profile_external_row_lookups = workflow.profile_external_row_lookups;
			diagnostic.profile_external_row_lookup_detail = workflow.profile_external_row_lookup_detail;
			diagnostic.previous = session.external_storage_telemetry(false);
			diagnostic.starting_batch = session.status().batches;
			diagnostic.worker_active = session.status().worker_active_nanoseconds;
			diagnostic.admission = session.status().coordinator_admission_nanoseconds;
			diagnostic.merge = session.status().merge_nanoseconds;
			diagnostic.elapsed = session.status().elapsed_wall_nanoseconds;
			diagnostic.checkpoint_wall_nanoseconds = session.status().checkpoint_wall_nanoseconds;
			diagnostic.next_workflow_batch = multiway_memory_saturating_add(session.status().batches, 1U);
			session.set_external_publication_observer(record_component_publication, &diagnostic);
			const auto started = std::chrono::steady_clock::now();
			std::ostringstream out;
			out << "{\"event\":\"start\",\"schema\":1,\"workflow_batch\":" << session.status().batches
				<< ",\"profile_external_row_lookups\":"
				<< (diagnostic.profile_external_row_lookups ? "true" : "false")
				<< ",\"profile_external_row_lookup_detail\":"
				<< (diagnostic.profile_external_row_lookup_detail ? "true" : "false")
				<< ",\"external_row_lookup_profile_scope\":\"rows record-store lookup inclusive of cache and run search, excluding mutex wait\""
				<< ",\"external_row_lookup_profile_overhead\":\"one steady-clock interval per row-store lookup; diagnostic runs only\""
				<< ",\"external_row_lookup_detail_scope\":\"opt-in scalar and bulk row-store cache/search composition with run-size bins, plus bounded catalog compaction input lineage, accounted bytes, and phase timings; excludes mutex wait\""
				<< ",\"external_row_lookup_detail_overhead\":\"row lookup counter updates, two steady-clock reads per scalar index/data operation, and four phase intervals per catalog compaction with a fixed 16-event history; diagnostic runs only\""
				<< ",\"storage_generation\":" << diagnostic.previous.training_generation
				<< ",\"store_committed_batch\":" << diagnostic.previous.committed_batch << '}';
			diagnostic_journal->append(out.str());
			diagnostic.previous_monitor_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
		}
		const auto record_checkpoint_diagnostics = [&](std::uint64_t duration, std::uint64_t bytes) {
			if (!diagnostic_journal)
				return;
			const auto started = std::chrono::steady_clock::now();
			const auto& generation = external_resume->generation;
			std::ostringstream out;
			out << "{\"event\":\"checkpoint\",\"workflow_batch\":" << session.status().batches
				<< ",\"invocation_batch\":" << session.status().batches - diagnostic.starting_batch
				<< ",\"storage_generation\":" << generation.generation
				<< ",\"store_committed_batch\":" << generation.committed_batch_number
				<< ",\"checkpoint_ns\":" << duration << ",\"checkpoint_bytes\":" << bytes
				<< ",\"previous_monitor_ns\":" << diagnostic.previous_monitor_nanoseconds << '}';
			diagnostic_journal->append(out.str());
			diagnostic.previous_monitor_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
		};
		const auto progress_started_at = std::chrono::steady_clock::now();
		auto live_progress = progress_enabled && batches != 0U
			? texas::logging::Progress::start("training progress", batches)
			: texas::logging::Progress{};
		MultiwayTrainingProgressContext progress_context{
			progress_enabled,
			progress_memory,
			progress_speed,
			progress_interval,
			session.status().batches,
			batches,
			workers.effective,
			&live_progress,
			session.status().trajectories,
			session.status().trajectories,
			progress_started_at,
			progress_started_at,
			diagnostic_journal ? &diagnostic : nullptr
		};
		std::uint64_t remaining_batches = batches;
		std::uint64_t checkpoint_bytes = 0U;
		MultiwayTrainingCheckpointWriteResult last_checkpoint_write{};
		std::uint64_t checkpoint_write_nanoseconds = 0U;
		MultiwayCheckpointTelemetry checkpoint_telemetry{};
		bool checkpoint_snapshots_recorded = false;
		const auto publish_training_failure = [&]() {
			auto failure_report = make_multiway_training_report(
				session.status(), session.status().merged_stream_fingerprint,
				make_evidence_header(MULTIWAY_TRAINING_REPORT_SCHEMA_VERSION,
					config.identity(), workflow.fingerprint()),
				workflow.process_memory_limit_bytes, wrapper_elapsed_nanoseconds());
			failure_report.checkpoint_bytes = checkpoint_bytes;
			populate_storage_report(failure_report, &session);
			failure_report.checkpoint_write_nanoseconds = checkpoint_write_nanoseconds;
			failure_report.checkpoint_telemetry = checkpoint_telemetry;
			failure_report.failed = true;
			save_multiway_training_report_atomic(
				report_path.empty() ? output_path.string() + ".json" : report_path,
				failure_report);
		};
		try
		{
			if (remaining_batches == 0U && !resume_path.empty())
			{
				if (!checkpoint_path.parent_path().empty())
					std::filesystem::create_directories(checkpoint_path.parent_path());
				session.record_process_memory_snapshot(MultiwayMemoryPhase::BeforeCheckpoint);
				const auto checkpoint_start = std::chrono::steady_clock::now();
				texas::logging::flush();
				if (config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
				{
					external_resume = session.save_external_checkpoint_atomic(checkpoint_path,
						workflow_identity_hash, storage_identity_hash);
					checkpoint_bytes = static_cast<std::uint64_t>(std::filesystem::file_size(checkpoint_path));
				}
				else
				{
					last_checkpoint_write = session.save_checkpoint_atomic(checkpoint_path);
					checkpoint_telemetry.accumulate(last_checkpoint_write.telemetry);
					checkpoint_bytes = last_checkpoint_write.serialized_bytes;
				}
				const auto checkpoint_elapsed = static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - checkpoint_start)
						.count());
				checkpoint_write_nanoseconds += checkpoint_elapsed;
				record_checkpoint_diagnostics(checkpoint_elapsed, checkpoint_bytes);
				session.record_process_memory_snapshot(MultiwayMemoryPhase::AfterCheckpoint);
				checkpoint_snapshots_recorded = true;
			}
			while (remaining_batches != 0U)
			{
				const auto next = std::min(remaining_batches, workflow.checkpoint_interval);
				log_line("training started: running batches " + std::to_string(batches - remaining_batches + 1U) + "-" + std::to_string(batches - remaining_batches + next));
				session.run_batches(next, report_multiway_training_progress, &progress_context);
				remaining_batches -= next;
				if (!checkpoint_path.empty())
				{
					if (!checkpoint_path.parent_path().empty())
					{
						std::filesystem::create_directories(checkpoint_path.parent_path());
					}
					const bool capture_checkpoint_phases = remaining_batches == 0U;
					if (capture_checkpoint_phases)
					{
						session.record_process_memory_snapshot(MultiwayMemoryPhase::BeforeCheckpoint);
					}
					const auto checkpoint_start = std::chrono::steady_clock::now();
					texas::logging::flush();
					if (config.limits.storage_backend == MultiwaySolverLimits::StorageBackend::ExternalCompactInt32)
					{
						external_resume = session.save_external_checkpoint_atomic(checkpoint_path,
							workflow_identity_hash, storage_identity_hash);
						checkpoint_bytes = std::max(checkpoint_bytes,
							static_cast<std::uint64_t>(std::filesystem::file_size(checkpoint_path)));
					}
					else
					{
						const auto checkpoint = session.save_checkpoint_atomic(checkpoint_path);
						last_checkpoint_write = checkpoint;
						checkpoint_telemetry.accumulate(checkpoint.telemetry);
						if (checkpoint.serialized_bytes == 0U)
							throw std::runtime_error("cannot measure training checkpoint");
						checkpoint_bytes = std::max(checkpoint_bytes, checkpoint.serialized_bytes);
					}
					const auto checkpoint_elapsed = static_cast<std::uint64_t>(
						std::chrono::duration_cast<std::chrono::nanoseconds>(
							std::chrono::steady_clock::now() - checkpoint_start)
							.count());
					checkpoint_write_nanoseconds += checkpoint_elapsed;
					if (diagnostic_journal)
						record_checkpoint_diagnostics(checkpoint_elapsed,
							static_cast<std::uint64_t>(std::filesystem::file_size(checkpoint_path)));
					if (capture_checkpoint_phases)
					{
						session.record_process_memory_snapshot(MultiwayMemoryPhase::AfterCheckpoint);
						checkpoint_snapshots_recorded = true;
					}
				}
			}
		}
		catch (const std::exception& error)
		{
			log_line("training failed: " + std::string(error.what()));
			publish_training_failure();
			throw;
		}
		catch (...)
		{
			log_line("training failed: unknown exception");
			publish_training_failure();
			throw;
		}
		const auto& status = session.status();
		auto training_report = make_multiway_training_report(
			status, status.merged_stream_fingerprint,
			make_evidence_header(MULTIWAY_TRAINING_REPORT_SCHEMA_VERSION,
				config.identity(), workflow.fingerprint()),
			workflow.process_memory_limit_bytes, wrapper_elapsed_nanoseconds());
		training_report.checkpoint_telemetry = checkpoint_telemetry;
		if (!pb12_coverage_only && (status.discarded_trajectories != 0U || status.preflop_rows == 0U || status.flop_rows == 0U || status.turn_rows == 0U || status.river_rows == 0U || status.terminal_visits == 0U))
		{
			training_report.failed = true;
			populate_storage_report(training_report, &session);
			save_multiway_training_report_atomic(
				report_path.empty() ? output_path.string() + ".json" : report_path,
				training_report);
			throw std::runtime_error("training failed the F1 coverage or discard gate");
		}
		if (!checkpoint_snapshots_recorded)
		{
			session.record_process_memory_snapshot(MultiwayMemoryPhase::BeforeCheckpoint);
			session.record_process_memory_snapshot(MultiwayMemoryPhase::AfterCheckpoint);
		}
		MultiwayFullBlueprintExportResult export_result;
		try
		{
			export_result = session.save_full_policy_atomic(output_path);
			if (pb12_targeted_coverage)
				verify_multiway_pb12_policy_file(output_path, config.identity());
		}
		catch (const std::exception& error)
		{
			log_line("training export or PB-12 policy verification failed: " + std::string(error.what()));
			publish_training_failure();
			throw;
		}
		catch (...)
		{
			log_line("training export failed: unknown exception");
			publish_training_failure();
			throw;
		}
		training_report = make_multiway_training_report(
			session.status(), status.merged_stream_fingerprint,
			make_evidence_header(MULTIWAY_TRAINING_REPORT_SCHEMA_VERSION,
				config.identity(), workflow.fingerprint()),
			workflow.process_memory_limit_bytes, wrapper_elapsed_nanoseconds());
		training_report.checkpoint_bytes = checkpoint_bytes;
		populate_storage_report(training_report, &session);
		training_report.checkpoint_planned_bytes = last_checkpoint_write.plan.serialized_bytes;
		training_report.checkpoint_scratch_bytes = last_checkpoint_write.peak_scratch_bytes;
		training_report.checkpoint_payload_hash = last_checkpoint_write.payload_hash;
		training_report.checkpoint_publication_mode = last_checkpoint_write.publication_mode;
		training_report.checkpoint_process_gate_status = last_checkpoint_write.process_gate.status;
		training_report.checkpoint_system_gate_status = last_checkpoint_write.system_gate.status;
		training_report.checkpoint_write_nanoseconds = checkpoint_write_nanoseconds;
		training_report.blueprint_bytes = session.status().export_telemetry.result_bytes;
		training_report.blueprint_export_nanoseconds = session.status().export_telemetry.duration_nanoseconds;
		save_multiway_training_report_atomic(
			report_path.empty() ? output_path.string() + ".json" : report_path,
			training_report);
		log_line("training export: plan_bytes=" + std::to_string(export_result.plan.serialized_bytes) + " result_bytes=" + std::to_string(export_result.serialized_bytes) + " sharded=" + std::to_string(export_result.sharded) + " shard_count=" + std::to_string(export_result.shard_count) + " manifest_bytes=" + std::to_string(export_result.manifest_bytes) + " policy_content_hash=" + std::to_string(export_result.policy_content_hash) + " payload_hash=" + std::to_string(export_result.payload_hash) + " duration_nanoseconds=" + std::to_string(session.status().export_telemetry.duration_nanoseconds) + " publication_mode=" + core::atomic_publish_mode_name(export_result.publication_mode) + " process_gate=" + multiway_export_process_rejection_reason_name(session.status().export_telemetry.process_gate.rejection_reason) + " system_gate=" + multiway_export_system_rejection_reason_name(session.status().export_telemetry.system_gate.rejection_reason));
		if (pb12_targeted_coverage)
			log_line("PB-12 targeted policy replay verified: exact_keys=8");
		if (pb12_coverage_only)
		{
			std::cout << "PB-12 targeted coverage admitted, exported, and replay verified: exact_keys=8; batches=0; policy="
					  << output_path.string() << std::endl;
		}
		log_line("training finished: batches=" + std::to_string(batches) + " trajectories=" + std::to_string(status.trajectories) + " blueprint=" + output_path.string());
		return EXIT_SUCCESS;
	}

	int run_evaluate(const std::filesystem::path& config_path,
		const std::filesystem::path& artifacts_path,
		std::uint64_t trajectories,
		const std::filesystem::path& report_path,
		std::size_t diagnostic_sample_limit)
	{
		using namespace texas;
		using namespace texas::solver::multiway;
		if (artifacts_path.empty() || trajectories == 0U)
		{
			throw std::invalid_argument("evaluate requires --artifacts and --duplicates");
		}
		const auto path_policy = make_default_multiway_workflow_path_policy();
		const auto authorized_artifacts_path = authorize_multiway_workflow_path(
			path_policy, artifacts_path, MultiwayWorkflowPathKind::InputDirectory);
		const auto buckets_path = authorize_multiway_workflow_path(
			path_policy, authorized_artifacts_path / "buckets.bin", MultiwayWorkflowPathKind::InputFile);
		const auto blueprint_path = authorize_multiway_workflow_path(
			path_policy, authorized_artifacts_path / "blueprint.bin", MultiwayWorkflowPathKind::InputFile);
		const auto output = authorize_multiway_workflow_path(
			path_policy,
			report_path.empty() ? authorized_artifacts_path / "lookup_report.json" : report_path,
			MultiwayWorkflowPathKind::OutputFile);
		const auto output_temporary = authorize_multiway_workflow_path(
			path_policy, output.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		(void)output_temporary;
		const auto workflow = load_multiway_workflow_config(config_path);
		if (!workflow.capacities_resolved())
		{
			throw std::invalid_argument("evaluate requires a sizing-frozen workflow configuration");
		}
		const auto buckets = load_multiway_bucket_registry(buckets_path);
		MultiwayBlueprintTrainingConfig config;
		config.blueprint = workflow.model;
		config.bucket_profile.flop_bucket_count = workflow.model.flop_bucket_count;
		config.bucket_profile.turn_bucket_count = workflow.model.turn_bucket_count;
		config.bucket_profile.river_bucket_count = workflow.model.river_bucket_count;
		config.rules = MultiwayGameRules::standard_6max();
		config.max_decision_depth = workflow.max_decision_depth;
		config.max_public_chance_depth = workflow.max_public_chance_depth;
		config.deterministic_seed = workflow.deterministic_seed;
		config.limits.seed = workflow.deterministic_seed;
		config.limits.worker_count = workflow.training_worker_count;
		config.limits.trajectories_per_batch = static_cast<std::uint32_t>(workflow.trajectories_per_batch);
		config.limits.max_public_states = static_cast<std::size_t>(workflow.maximum_public_states);
		config.limits.max_sparse_rows = static_cast<std::size_t>(workflow.maximum_sparse_rows);
		config.limits.max_sparse_values = static_cast<std::size_t>(workflow.maximum_sparse_values);
		config.limits.max_regret_delta_entries_per_worker = static_cast<std::size_t>(workflow.resolved_regret_delta_capacity());
		config.limits.max_continuation_delta_entries_per_worker = static_cast<std::size_t>(workflow.resolved_continuation_delta_capacity());
		config.limits.max_discovery_public_states_per_worker = static_cast<std::size_t>(workflow.resolved_discovery_public_state_capacity());
		config.limits.max_discovery_rows_per_worker = static_cast<std::size_t>(workflow.resolved_discovery_row_capacity());
		config.limits.storage_backend = MultiwaySolverLimits::StorageBackend::CompactInt32;
		const auto identity = config.identity();
		MultiwayPrivateConfig ranges;
		ranges.ranges.resize(6U);
		for (auto& range : ranges.ranges)
		{
			range.reserve(core::CANONICAL_HOLE_COMBINATION_COUNT);
			for (core::CanonicalComboId id = 0U; id < core::CANONICAL_HOLE_COMBINATION_COUNT; ++id)
			{
				range.push_back({ core::canonical_combos().cards(id), 1.0 });
			}
		}
		MultiwayActionAbstraction abstraction;
		const auto root = make_multiway_initial_blueprint_root(
			config.rules, std::move(ranges), abstraction,
			config.blueprint.action_abstraction_version, config.blueprint.terminal_model_version);
		const auto evidence = make_evidence_header(
			MULTIWAY_LOOKUP_QUALIFICATION_SCHEMA_VERSION, config.identity(), workflow.fingerprint());
		MultiwayLookupQualificationReport report;
		MultiwayLookupQualificationReport repeat;
		if (MultiwayFullBlueprintArtifacts::is_sharded_manifest(blueprint_path))
		{
			const auto blueprint = MultiwayMappedShardedBlueprintProvider::load_verified_for_policy_lookup(
				blueprint_path, identity);
			report = qualify_multiway_required_lookups(
				config, root, buckets, *blueprint, trajectories, evidence, diagnostic_sample_limit);
			repeat = qualify_multiway_required_lookups(
				config, root, buckets, *blueprint, trajectories, evidence);
		}
		else
		{
			const auto blueprint = MultiwayFullBlueprintArtifacts::load_verified_for_policy_lookup(
				blueprint_path, identity);
			report = qualify_multiway_required_lookups(
				config, root, buckets, blueprint, trajectories, evidence, diagnostic_sample_limit);
			repeat = qualify_multiway_required_lookups(
				config, root, buckets, blueprint, trajectories, evidence);
		}
		report.second_replay_fingerprint = repeat.replay_fingerprint;
		if (!output.parent_path().empty())
			std::filesystem::create_directories(output.parent_path());
		save_multiway_lookup_qualification_report_atomic(output, report);
		if (!report.passed() || repeat.lookup_hits != report.lookup_hits || repeat.missing_infosets != report.missing_infosets || repeat.missing_buckets != report.missing_buckets || repeat.action_menu_mismatches != report.action_menu_mismatches)
		{
			throw std::runtime_error("required blueprint lookup qualification failed");
		}
		return EXIT_SUCCESS;
	}

	int run_finalize(const std::filesystem::path& output_path,
		const std::filesystem::path& bucket_report,
		const std::filesystem::path& training_report,
		const std::filesystem::path& equivalence_report,
		const std::filesystem::path& lookup_first,
		const std::filesystem::path& lookup_second,
		texas::solver::multiway::MultiwayF1HumanRunRecord human_run)
	{
		using namespace texas::solver::multiway;
		if (output_path.empty())
			throw std::invalid_argument("finalize requires --output");
		const auto path_policy = make_default_multiway_workflow_path_policy();
		const auto authorized_output_path = authorize_multiway_workflow_path(
			path_policy, output_path, MultiwayWorkflowPathKind::OutputFile);
		const auto output_temporary = authorize_multiway_workflow_path(
			path_policy, authorized_output_path.string() + ".tmp", MultiwayWorkflowPathKind::AppendFile);
		(void)output_temporary;
		const auto authorize_input = [&path_policy](const std::filesystem::path& path) {
			return path.empty()
				? std::filesystem::path{}
				: authorize_multiway_workflow_path(
					  path_policy, path, MultiwayWorkflowPathKind::InputFile);
		};
		const auto authorized_bucket_report = authorize_input(bucket_report);
		const auto authorized_training_report = authorize_input(training_report);
		const auto authorized_equivalence_report = authorize_input(equivalence_report);
		const auto authorized_lookup_first = authorize_input(lookup_first);
		const auto authorized_lookup_second = authorize_input(lookup_second);
		if ((!authorized_bucket_report.empty() && authorized_bucket_report == authorized_output_path) || (!authorized_training_report.empty() && authorized_training_report == authorized_output_path) || (!authorized_equivalence_report.empty() && authorized_equivalence_report == authorized_output_path) || (!authorized_lookup_first.empty() && authorized_lookup_first == authorized_output_path) || (!authorized_lookup_second.empty() && authorized_lookup_second == authorized_output_path))
			throw std::invalid_argument("finalize input and output paths must be distinct");
		MultiwayF1AcceptanceInputPaths paths;
		paths.bucket_inspection_report = authorized_bucket_report;
		paths.training_report = authorized_training_report;
		paths.checkpoint_equivalence_report = authorized_equivalence_report;
		paths.first_lookup_report = authorized_lookup_first;
		paths.second_lookup_report = authorized_lookup_second;
		paths.human_run = std::move(human_run);
		finalize_multiway_f1_acceptance_atomic(authorized_output_path, paths);
		std::cout << "published F1 acceptance report: " << authorized_output_path.string() << "\n";
		return EXIT_SUCCESS;
	}

	bool consume_value(int& index, int argc, char** argv, std::string_view option)
	{
		if (std::string_view(argv[index]) != option || index + 1 >= argc)
			return false;
		++index;
		return true;
	}

	int run(std::string_view name, int argc, char** argv)
	{
		const Workflow workflow = workflow_from_name(name);
		std::filesystem::path config_path;
		std::filesystem::path output_path;
		std::filesystem::path input_path;
		std::filesystem::path report_path;
		std::filesystem::path checkpoint_dir;
		std::filesystem::path resume_path;
		std::filesystem::path external_storage_snapshot_directory;
		std::filesystem::path artifacts_path;
		std::filesystem::path bucket_report;
		std::filesystem::path training_report;
		std::filesystem::path equivalence_report;
		std::filesystem::path lookup_first;
		std::filesystem::path lookup_second;
		std::string operator_id;
		std::string start_utc;
		std::string end_utc;
		std::string command;
		std::filesystem::path machine_report;
		std::int32_t exit_code = -1;
		std::uint64_t batches = 0U;
		bool batches_specified = false;
		std::uint64_t duplicates = 0U;
		std::size_t lookup_diagnostic_limit = 0U;
		std::uint32_t threads = (std::min)(texas::solver::multiway::MULTIWAY_BUCKET_DEFAULT_THREADS,
			texas::solver::multiway::multiway_bucket_physical_core_count());
		bool threads_specified = false;
		bool pin_workers = false;
		bool authorize_50m_stage = false;
		bool profile_external_export = false;
		bool pb12_targeted_coverage = false;
		bool pb12_coverage_only = false;
		bool enforce_pb12_disk_amplification_bound = false;
		auto scheduler_mode = texas::solver::multiway::MultiwaySchedulerMode::Fixed;
		bool scheduler_specified = false;
		std::uint32_t dynamic_chunk_size = texas::MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE;
		bool dynamic_chunk_size_specified = false;
		std::uint64_t benchmark_tables = 0U;
		std::uint64_t benchmark_start = 0U;
		std::string benchmark_mode = "build-only";
		bool progress_enabled = true;
		bool progress_memory = false;
		bool progress_speed = false;
		std::uint64_t inspect_progress_interval =
			texas::solver::multiway::MULTIWAY_BUCKET_INSPECTION_DEFAULT_PROGRESS_INTERVAL;
		std::uint64_t training_progress_interval = 1U;
		auto inspect_hash_mode = texas::solver::multiway::MultiwayBucketInspectionHashMode::Parallel;
		for (int index = 1; index < argc; ++index)
		{
			const std::string_view argument(argv[index]);
			if (argument == "--no-console-log" || argument == "--no-file-log" || argument == "--no-log" || argument == "--quiet")
				continue;
			if (argument == "--log-config" || argument == "--log-level" || argument == "--log-file" || argument == "--log-color")
			{
				if (!consume_value(index, argc, argv, argument))
				{
					std::cerr << argument << " requires a value\n";
					return EXIT_FAILURE;
				}
				continue;
			}
			if (argument == "--help")
			{
				print_help(name, workflow);
				return EXIT_SUCCESS;
			}
			if (argument == "--tiny")
				return run_tiny_pipeline();
			if (argument == "--authorize-50m")
			{
				authorize_50m_stage = true;
				continue;
			}
			if (argument == "--profile-external-export")
			{
				profile_external_export = true;
				continue;
			}
			if (argument == "--pb12-targeted-coverage")
			{
				pb12_targeted_coverage = true;
				continue;
			}
			if (argument == "--pb12-disk-amplification-bound")
			{
				enforce_pb12_disk_amplification_bound = true;
				continue;
			}
			if (argument == "--pb12-coverage-only")
			{
				pb12_coverage_only = true;
				pb12_targeted_coverage = true;
				continue;
			}
			if (argument == "--config" || argument == "--seed" || argument == "--batches" || argument == "--checkpoint-dir" || argument == "--resume" || argument == "--external-storage-snapshot-dir" || argument == "--output" || argument == "--input" || argument == "--report" || argument == "--artifacts" || argument == "--duplicates" || argument == "--diagnostic-limit" || argument == "--threads" || argument == "--pin-workers" || argument == "--scheduler" || argument == "--dynamic-chunk-size" || argument == "--benchmark-start" || argument == "--benchmark-tables" || argument == "--benchmark-mode" || argument == "--progress" || argument == "--progress-every" || argument == "--progress-memory" || argument == "--progress-speed" || argument == "--hash" || argument == "--bucket-report" || argument == "--training-report" || argument == "--equivalence-report" || argument == "--lookup-first" || argument == "--lookup-second" || argument == "--operator" || argument == "--start-utc" || argument == "--end-utc" || argument == "--command" || argument == "--machine-report" || argument == "--exit-code")
			{
				if (!consume_value(index, argc, argv, argument))
				{
					std::cerr << argument << " requires a value\n";
					return EXIT_FAILURE;
				}
				if (argument == "--config")
					config_path = argv[index];
				if (argument == "--output")
					output_path = argv[index];
				if (argument == "--input")
					input_path = argv[index];
				if (argument == "--report")
					report_path = argv[index];
				if (argument == "--checkpoint-dir")
					checkpoint_dir = argv[index];
				if (argument == "--resume")
					resume_path = argv[index];
				if (argument == "--external-storage-snapshot-dir")
					external_storage_snapshot_directory = argv[index];
				if (argument == "--artifacts")
					artifacts_path = argv[index];
				if (argument == "--batches")
				{
					batches = std::stoull(argv[index]);
					batches_specified = true;
				}
				if (argument == "--duplicates")
					duplicates = std::stoull(argv[index]);
				if (argument == "--diagnostic-limit")
				{
					const auto parsed = std::stoull(argv[index]);
					if (parsed > texas::solver::multiway::MULTIWAY_MAX_LOOKUP_DIAGNOSTIC_SAMPLES)
						throw std::invalid_argument("--diagnostic-limit must be between 0 and 16");
					lookup_diagnostic_limit = static_cast<std::size_t>(parsed);
				}
				if (argument == "--threads")
				{
					const auto parsed = std::stoull(argv[index]);
					if (parsed > std::numeric_limits<std::uint32_t>::max())
					{
						throw std::invalid_argument("--threads exceeds uint32 range");
					}
					threads = static_cast<std::uint32_t>(parsed);
					threads_specified = true;
				}
				if (argument == "--pin-workers")
				{
					const std::string_view value(argv[index]);
					if (value == "true")
						pin_workers = true;
					else if (value == "false")
						pin_workers = false;
					else
						throw std::invalid_argument("--pin-workers must be true or false");
				}
				if (argument == "--scheduler")
				{
					const std::string_view value(argv[index]);
					if (value == "fixed")
						scheduler_mode = texas::solver::multiway::MultiwaySchedulerMode::Fixed;
					else if (value == "static-block")
						scheduler_mode = texas::solver::multiway::MultiwaySchedulerMode::StaticBlock;
					else if (value == "dynamic")
						scheduler_mode = texas::solver::multiway::MultiwaySchedulerMode::Dynamic;
					else
						throw std::invalid_argument("--scheduler must be fixed, static-block, or dynamic");
					scheduler_specified = true;
				}
				if (argument == "--dynamic-chunk-size")
				{
					const auto parsed = std::stoull(argv[index]);
					if (parsed == 0U || parsed > std::numeric_limits<std::uint32_t>::max())
						throw std::invalid_argument("--dynamic-chunk-size must be in uint32 range and non-zero");
					dynamic_chunk_size = static_cast<std::uint32_t>(parsed);
					dynamic_chunk_size_specified = true;
				}
				if (argument == "--benchmark-tables")
					benchmark_tables = std::stoull(argv[index]);
				if (argument == "--benchmark-start")
					benchmark_start = std::stoull(argv[index]);
				if (argument == "--benchmark-mode")
					benchmark_mode = argv[index];
				if (argument == "--progress")
				{
					const std::string_view value(argv[index]);
					if (value == "true")
						progress_enabled = true;
					else if (value == "false")
						progress_enabled = false;
					else
						throw std::invalid_argument("--progress must be true or false");
				}
				if (argument == "--progress-every")
				{
					const auto interval = std::stoull(argv[index]);
					if (interval == 0U)
						throw std::invalid_argument("--progress-every must be positive");
					inspect_progress_interval = interval;
					training_progress_interval = interval;
				}
				if (argument == "--progress-memory")
				{
					const std::string_view value(argv[index]);
					if (value == "true")
						progress_memory = true;
					else if (value == "false")
						progress_memory = false;
					else
						throw std::invalid_argument("--progress-memory must be true or false");
				}
				if (argument == "--progress-speed")
				{
					const std::string_view value(argv[index]);
					if (value == "true")
						progress_speed = true;
					else if (value == "false")
						progress_speed = false;
					else
						throw std::invalid_argument("--progress-speed must be true or false");
				}
				if (argument == "--hash")
				{
					const std::string_view value(argv[index]);
					if (value == "parallel")
						inspect_hash_mode = texas::solver::multiway::MultiwayBucketInspectionHashMode::Parallel;
					else if (value == "legacy")
						inspect_hash_mode = texas::solver::multiway::MultiwayBucketInspectionHashMode::Legacy;
					else if (value == "both")
						inspect_hash_mode = texas::solver::multiway::MultiwayBucketInspectionHashMode::Both;
					else
						throw std::invalid_argument("--hash must be parallel, legacy, or both");
				}
				if (argument == "--bucket-report")
					bucket_report = argv[index];
				if (argument == "--training-report")
					training_report = argv[index];
				if (argument == "--equivalence-report")
					equivalence_report = argv[index];
				if (argument == "--lookup-first")
					lookup_first = argv[index];
				if (argument == "--lookup-second")
					lookup_second = argv[index];
				if (argument == "--operator")
					operator_id = argv[index];
				if (argument == "--start-utc")
					start_utc = argv[index];
				if (argument == "--end-utc")
					end_utc = argv[index];
				if (argument == "--command")
					command = argv[index];
				if (argument == "--machine-report")
					machine_report = argv[index];
				if (argument == "--exit-code")
					exit_code = static_cast<std::int32_t>(std::stoll(argv[index]));
				continue;
			}
			std::cerr << "unknown option: " << argument << "\n";
			return EXIT_FAILURE;
		}
		if (!external_storage_snapshot_directory.empty() && (workflow != Workflow::Train || config_path.empty()))
			throw std::invalid_argument("--external-storage-snapshot-dir requires train and --config");
		if ((pb12_targeted_coverage || pb12_coverage_only) && workflow != Workflow::Train)
			throw std::invalid_argument("PB-12 targeted coverage options require the train workflow");
		if (enforce_pb12_disk_amplification_bound && workflow != Workflow::Train)
			throw std::invalid_argument("--pb12-disk-amplification-bound requires the train workflow");
		if (workflow != Workflow::Finalize && !config_path.empty())
		{
			const auto path_policy = texas::solver::multiway::make_default_multiway_workflow_path_policy();
			config_path = texas::solver::multiway::authorize_multiway_workflow_path(
				path_policy, config_path,
				texas::solver::multiway::MultiwayWorkflowPathKind::InputFile);
		}
		if (workflow == Workflow::Buckets && !config_path.empty() && benchmark_tables != 0U)
		{
			if (benchmark_mode != "build-only" && benchmark_mode != "end-to-end")
			{
				throw std::invalid_argument("--benchmark-mode must be build-only or end-to-end");
			}
			return run_bucket_benchmark(config_path, benchmark_start, benchmark_tables, threads, benchmark_mode == "end-to-end");
		}
		if (workflow == Workflow::Buckets && !config_path.empty() && !output_path.empty())
		{
			return run_buckets(config_path, output_path, checkpoint_dir, threads);
		}
		if (workflow == Workflow::Inspect && !config_path.empty() && !input_path.empty())
		{
			return run_inspect(config_path, input_path, report_path, progress_enabled, inspect_progress_interval, threads, inspect_hash_mode);
		}
		if (workflow == Workflow::Train && !config_path.empty())
		{
			return run_train(config_path, input_path, output_path, batches, batches_specified,
				report_path, checkpoint_dir,
				resume_path, external_storage_snapshot_directory,
				threads_specified ? threads : 0U, pin_workers, progress_enabled,
				training_progress_interval, progress_memory, progress_speed, scheduler_mode, scheduler_specified,
				dynamic_chunk_size, dynamic_chunk_size_specified, authorize_50m_stage,
				profile_external_export, pb12_targeted_coverage, pb12_coverage_only,
				enforce_pb12_disk_amplification_bound);
		}
		if (workflow == Workflow::Evaluate && !config_path.empty())
		{
			return run_evaluate(config_path, artifacts_path, duplicates, report_path,
				lookup_diagnostic_limit);
		}
		if (workflow == Workflow::Finalize)
		{
			return run_finalize(output_path, bucket_report, training_report, equivalence_report,
				lookup_first, lookup_second,
				{ operator_id, start_utc, end_utc, command, machine_report.string(), exit_code });
		}
		std::cerr << name << " requires an explicit workflow configuration; use --help\n";
		return EXIT_FAILURE;
	}

} // namespace

int main(int argc, char** argv) noexcept
{
	try
	{
		if (argc > 1 && std::string_view(argv[1]) == "--provenance")
			return print_binary_provenance();
		bool help_requested = false;
		for (int index = 1; index < argc; ++index)
			help_requested = help_requested || std::string_view(argv[index]) == "--help";
		texas::logging::Config logging_config;
		if (!help_requested)
		{
			texas::logging::BootstrapError option_error;
			const auto overrides = texas::logging::scan_logging_options(argc, argv, option_error);
			if (!option_error.reason.empty())
			{
				std::cerr << "logging option error: " << option_error.key << ": " << option_error.reason << "\n";
				return EXIT_FAILURE;
			}
			auto environment = texas::logging::process_environment();
			auto config_path = texas::logging::select_config_path(environment, overrides);
			auto loaded = config_path.empty() ? texas::logging::ConfigLoadResult{} : texas::logging::load_config(config_path);
			if (!loaded.ok)
			{
				std::cerr << "logging configuration error: " << loaded.error.key << ": " << loaded.error.reason << "\n";
				return EXIT_FAILURE;
			}
			loaded = texas::logging::merge_config(std::move(loaded.config), environment, overrides);
			if (!loaded.ok)
			{
				std::cerr << "logging configuration error: " << loaded.error.key << ": " << loaded.error.reason << "\n";
				return EXIT_FAILURE;
			}
			logging_config = std::move(loaded.config);
		}
		texas::logging::LoggingSession logging_session(logging_config);
		if (!logging_session.ok())
		{
			std::cerr << "logging initialization failed: " << logging_session.message() << "\n";
			return EXIT_FAILURE;
		}
		const std::string_view executable = argc == 0 ? "multiway" : argv[0];
		const auto slash = executable.find_last_of("/\\");
		auto name = executable.substr(slash == std::string_view::npos ? 0 : slash + 1);
		if (name.size() > 4U && name.substr(name.size() - 4U) == ".exe")
		{
			name.remove_suffix(4U);
		}
		if (name == "texas_multiway_train" || name == "texas_multiway_train_tracy")
			return run("train", argc, argv);
		if (name == "texas_multiway_buckets")
			return run("buckets", argc, argv);
		if (name == "texas_multiway_inspect")
			return run("inspect", argc, argv);
		if (name == "texas_multiway_finalize")
			return run("finalize", argc, argv);
		return run("evaluate", argc, argv);
	}
	catch (const std::exception& error)
	{
		std::cerr << "workflow failed: " << error.what() << "\n";
		return EXIT_FAILURE;
	}
	catch (...)
	{
		std::cerr << "workflow failed: unknown exception\n";
		return EXIT_FAILURE;
	}
}
