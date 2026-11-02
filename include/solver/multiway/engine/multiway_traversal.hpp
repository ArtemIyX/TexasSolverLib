#pragma once

/** @file
 * Multiway sampled traversal, bounded worker streams, and batch execution APIs.
 */

#include "solver/multiway/engine/multiway_cfr.hpp"
#include "solver/multiway/continuation/multiway_continuation_selector.hpp"
#include "solver/multiway/abstraction/multiway_action_abstraction.hpp"
#include "solver/multiway/abstraction/multiway_bucket_model.hpp"
#include "solver/multiway/continuation/multiway_leaf_evaluator.hpp"
#include "solver/multiway/abstraction/multiway_public_builder.hpp"
#include "solver/multiway/engine/multiway_scheduler.hpp"
#include "solver/multiway/session/multiway_search_profile.hpp"
#include "solver/multiway/engine/multiway_solver.hpp"
#include "solver/multiway/abstraction/multiway_terminal_adapter.hpp"
#include "solver/multiway/engine/multiway_allocation_probe.hpp"
#include "solver/multiway/engine/multiway_worker_topology.hpp"

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace texas::solver::multiway
{

	class MultiwayBlueprintPolicyProvider;
	struct MultiwayBlueprintLookupAudit;
	class MultiwayFutureBucketArtifact;

	inline constexpr std::uint32_t MULTIWAY_MAX_DECISION_DEPTH = 64U;
	inline constexpr std::uint32_t MULTIWAY_MAX_PUBLIC_CHANCE_DEPTH = 3U;
	// The production abstraction emits at most five entries; one exact off-tree
	// insertion needs six. Two spare entries keep the boundary explicit.
	inline constexpr std::size_t MULTIWAY_MAX_TRAVERSAL_ACTIONS = MULTIWAY_MAX_ABSTRACTED_ACTIONS;
	inline constexpr std::size_t MULTIWAY_MAX_TRAVERSAL_FRAMES =
		MULTIWAY_MAX_DECISION_DEPTH + 2U * MULTIWAY_MAX_PUBLIC_CHANCE_DEPTH + 2U;

	/** Bounded, owning-free public state stored at one traversal recursion depth. */
#pragma pack(push, 8)
	struct MultiwayTraversalFrame
	{
		MultiwayPublicStateId id{};
		MultiwayPublicStateId parent_id{};
		std::uint64_t canonical_history_id = 0U;
		MultiwayPublicParentEdgeKind incoming_kind = MultiwayPublicParentEdgeKind::None;
		MultiwayActionDescriptor incoming_action{};
		std::uint8_t dealt_card = 0U;
		std::array<std::uint8_t, 3U> dealt_cards{};
		std::uint8_t dealt_card_count = 0U;
		std::array<std::uint8_t, 5U> transition_board{};
		std::uint8_t transition_board_count = 0U;
		MultiwayFixedState betting{};
		std::array<std::uint8_t, 5U> board{};
		std::uint8_t board_count = 0U;
		MultiwayBoardRunoutState board_runout{};
		std::array<MultiwayActionDescriptor, MULTIWAY_MAX_TRAVERSAL_ACTIONS> legal_actions{};
		std::uint8_t legal_action_count = 0U;
		std::size_t history_count = 0U;

		void copy_incoming_edge(const MultiwayPublicParentEdge& edge);
		void write_incoming_edge(MultiwayPublicParentEdge& edge) const;
		[[nodiscard]] MultiwayPublicStateView view(
			const std::vector<MultiwayPublicHistoryEntry>& history,
			const MultiwayPublicParentEdge& edge) const noexcept;
		[[nodiscard]] MultiwayPublicStateDescriptor materialize(
			const std::vector<MultiwayPublicHistoryEntry>& history,
			MultiwayPublicParentEdge& edge) const;
		void refresh_identity(
			const std::vector<MultiwayPublicHistoryEntry>& history,
			MultiwayPublicParentEdge& edge);
	};
#pragma pack(pop)

	/** Fixed discovery metadata; history and legal menus use stream-owned arenas. */
#pragma pack(push, 8)
	struct MultiwayDiscoveryBettingSnapshot
	{
		std::array<int, kMultiwayFixedMaxSeats> stacks{};
		std::array<int, kMultiwayFixedMaxSeats> contributions{};
		std::array<int, kMultiwayFixedMaxSeats> street_contributions{};
		std::array<std::uint8_t, kMultiwayFixedMaxSeats> folded{};
		std::array<std::uint8_t, kMultiwayFixedMaxSeats> all_in{};
		std::array<std::uint8_t, kMultiwayFixedMaxSeats> may_raise{};
		std::array<std::uint8_t, kMultiwayFixedMaxSeats> pending{};
		std::array<std::uint8_t, kMultiwayFixedMaxSeats> has_acted{};
		std::array<int, kMultiwayFixedMaxSeats> bet_faced_when_acted{};
		std::uint8_t stacks_count = 0U;
		std::uint8_t contributions_count = 0U;
		std::uint8_t street_contributions_count = 0U;
		std::uint8_t folded_count = 0U;
		std::uint8_t all_in_count = 0U;
		std::uint8_t may_raise_count = 0U;
		std::uint8_t pending_count = 0U;
		std::uint8_t has_acted_count = 0U;
		std::uint8_t bet_faced_when_acted_count = 0U;
		core::PlayerId current_player = -1;
		core::PlayerId last_aggressor = -1;
		int current_bet = 0;
		int last_full_raise_size = 0;
		int big_blind = 0;
		Street street = Street::Flop;
	};

	struct MultiwayDiscoveryRecord
	{
		MultiwayPublicStateId id{};
		MultiwayPublicStateId parent_id{};
		std::uint64_t canonical_history_id = 0U;
		MultiwayPublicParentEdgeKind incoming_kind = MultiwayPublicParentEdgeKind::None;
		MultiwayActionDescriptor incoming_action{};
		std::uint8_t dealt_card = 0U;
		std::array<std::uint8_t, 3U> dealt_cards{};
		std::uint8_t dealt_card_count = 0U;
		std::array<std::uint8_t, 5U> transition_board{};
		std::uint8_t transition_board_count = 0U;
		MultiwayDiscoveryBettingSnapshot betting{};
		std::array<std::uint8_t, 5U> board{};
		std::uint8_t board_count = 0U;
		MultiwayBoardRunoutState board_runout{};
		std::size_t history_offset = 0U;
		std::size_t history_count = 0U;
		std::size_t legal_action_offset = 0U;
		std::uint8_t legal_action_count = 0U;
	};
#pragma pack(pop)

	[[nodiscard]] inline std::size_t multiway_discovery_history_capacity(
		std::size_t public_state_capacity,
		std::size_t history_entries_per_state)
	{
		if (public_state_capacity != 0U &&
			history_entries_per_state > std::numeric_limits<std::size_t>::max() / public_state_capacity)
		{
			throw std::length_error("multiway discovery history capacity overflows size_t");
		}
		return public_state_capacity * history_entries_per_state;
	}

	[[nodiscard]] inline std::size_t multiway_discovery_menu_capacity(
		std::size_t public_state_capacity,
		std::size_t menu_entries_per_state = MULTIWAY_MAX_TRAVERSAL_ACTIONS)
	{
		if (public_state_capacity != 0U &&
			menu_entries_per_state > std::numeric_limits<std::size_t>::max() / public_state_capacity)
		{
			throw std::length_error("multiway discovery menu capacity overflows size_t");
		}
		return public_state_capacity * menu_entries_per_state;
	}

	/** Reusable dynamic scratch backing bounded worker traversal frames. */
#pragma pack(push, 8)
	struct MultiwayTraversalScratch
	{
		std::array<MultiwayTraversalFrame, MULTIWAY_MAX_TRAVERSAL_FRAMES> frames{};
		std::vector<MultiwayPublicHistoryEntry> history;
		std::vector<std::uint8_t> board;
		MultiwayPublicParentEdge incoming_edge;
		MultiwayBettingSnapshot leaf_betting;
		std::vector<std::uint8_t> leaf_board;
		std::array<std::int32_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> external_read_regrets{};
		std::array<std::uint64_t, MULTIWAY_MAX_ABSTRACTED_ACTIONS> external_read_masses{};
	};
#pragma pack(pop)

	[[nodiscard]] inline std::uint64_t multiway_traversal_scratch_bytes(
		std::uint64_t history_capacity) noexcept
	{
		std::uint64_t total = sizeof(MultiwayTraversalScratch);
		const auto add_buffer = [&total](std::uint64_t count, std::uint64_t element_size) noexcept {
			if (count != 0U && element_size > std::numeric_limits<std::uint64_t>::max() / count)
			{
				total = std::numeric_limits<std::uint64_t>::max();
				return;
			}
			const auto bytes = count * element_size;
			if (bytes > std::numeric_limits<std::uint64_t>::max() - total)
				total = std::numeric_limits<std::uint64_t>::max();
			else
				total += bytes;
		};
		add_buffer(history_capacity, sizeof(MultiwayPublicHistoryEntry));
		add_buffer(5U + 3U + 5U + 5U, sizeof(std::uint8_t));
		add_buffer(4U * kMultiwayFixedMaxSeats, sizeof(int));
		add_buffer(5U * kMultiwayFixedMaxSeats, sizeof(bool));
		add_buffer(MULTIWAY_MAX_TRAVERSAL_ACTIONS + 8U, sizeof(MultiwayActionDescriptor));
		return total;
	}

	/** Bounded worker-local stream of newly discovered states and solver rows. */
	class MultiwayDiscoveryStream
	{
	private:
		struct AllowPayloadGrowthTag {};

	public:
		/** Reserves matching public-state and row capacities. */
		explicit MultiwayDiscoveryStream(std::size_t capacity = 0U)
			: MultiwayDiscoveryStream(capacity, capacity) {}

		/** Reserves bounded records, history/menu arenas, and row capacity. */
		MultiwayDiscoveryStream(
			std::size_t public_state_capacity,
			std::size_t row_capacity,
			std::size_t history_entry_capacity,
			std::size_t menu_entry_capacity)
			: public_state_capacity_(public_state_capacity), row_capacity_(row_capacity),
			  history_entry_capacity_(history_entry_capacity), menu_entry_capacity_(menu_entry_capacity),
			  allow_payload_growth_(false)
		{
			public_state_records_.reserve(public_state_capacity_);
			history_arena_.reserve(history_entry_capacity_);
			menu_arena_.reserve(menu_entry_capacity_);
			rewind_order_scratch_.reserve(public_state_capacity_);
			rows_.reserve(row_capacity_);
		}
		/** Reserves a bounded action-menu arena for the supported menu width. */
		MultiwayDiscoveryStream(
			std::size_t public_state_capacity,
			std::size_t row_capacity,
			std::size_t history_entry_capacity)
			: MultiwayDiscoveryStream(
				public_state_capacity, row_capacity, history_entry_capacity,
				multiway_discovery_menu_capacity(public_state_capacity)) {}
		/** Uses the supported decision-depth bound for empty-root histories. */
		MultiwayDiscoveryStream(std::size_t public_state_capacity, std::size_t row_capacity)
			: MultiwayDiscoveryStream(
				public_state_capacity, row_capacity,
				multiway_discovery_history_capacity(public_state_capacity, MULTIWAY_MAX_DECISION_DEPTH),
				multiway_discovery_menu_capacity(public_state_capacity), AllowPayloadGrowthTag{}) {}

		/** Appends a discovered public state if the bounded stream has capacity. */
		[[nodiscard]] bool try_append_public_state(const MultiwayPublicStateDescriptor& state);
		/** Copies a borrowed traversal view into fixed metadata and payload arenas. */
		[[nodiscard]] bool try_append_public_state(const MultiwayPublicStateView& state);
		/** Appends an infoset row shape if the bounded stream has capacity. */
		[[nodiscard]] bool try_append_row(const MultiwaySparseRowShape& shape) noexcept;
		/** Clears buffered values and capacity-exhaustion flags. */
		void rewind() noexcept;
		/** Sorts discoveries into deterministic merge order. */
		void sort_fixed_order() noexcept;
		/** Prepares buffered state and row streams for coordinator merge. */
		void prepare_for_merge();
		[[nodiscard]] bool overflowed() const noexcept { return overflowed_; }
		[[nodiscard]] bool public_state_capacity_exhausted() const noexcept { return public_state_capacity_exhausted_; }
		[[nodiscard]] bool row_capacity_exhausted() const noexcept { return row_capacity_exhausted_; }
		[[nodiscard]] const std::vector<MultiwayDiscoveryRecord>& public_state_records() const noexcept { return public_state_records_; }
		[[nodiscard]] const std::vector<MultiwayPublicHistoryEntry>& history_arena() const noexcept { return history_arena_; }
		[[nodiscard]] const std::vector<MultiwayActionDescriptor>& menu_arena() const noexcept { return menu_arena_; }
		[[nodiscard]] MultiwayPublicStateDescriptor materialize_public_state(std::size_t index) const;
		/** Cold compatibility snapshot; reacquire after any stream mutation. */
		[[nodiscard]] const std::vector<MultiwayPublicStateDescriptor>& public_states() const;
		[[nodiscard]] const std::vector<MultiwaySparseRowShape>& rows() const noexcept { return rows_; }
		[[nodiscard]] std::size_t public_state_count() const noexcept { return public_state_records_.size(); }
		[[nodiscard]] std::size_t row_count() const noexcept { return rows_.size(); }
		[[nodiscard]] MultiwayMemoryComponent memory_snapshot() const noexcept;
		[[nodiscard]] std::uint64_t terminal_visits() const noexcept { return terminal_visits_; }
		[[nodiscard]] std::uint64_t leaf_visits() const noexcept { return leaf_visits_; }
		[[nodiscard]] std::uint64_t missing_lookup_requests() const noexcept { return missing_lookup_requests_; }
		void record_terminal_visit() noexcept { ++terminal_visits_; }
		void record_leaf_visit() noexcept { ++leaf_visits_; }
		void record_missing_lookup() noexcept { ++missing_lookup_requests_; }
		/** Truncates values and restores counters to a prior traversal boundary. */
		void rewind_to(
			std::size_t public_state_count,
			std::size_t row_count,
			std::uint64_t terminal_visits,
			std::uint64_t leaf_visits,
			std::uint64_t missing_lookup_requests) noexcept;

	private:
		friend class MultiwayRootBatchRunner;
		MultiwayDiscoveryStream(
			std::size_t public_state_capacity,
			std::size_t row_capacity,
			std::size_t history_entry_capacity,
			std::size_t menu_entry_capacity,
			AllowPayloadGrowthTag)
			: public_state_capacity_(public_state_capacity), row_capacity_(row_capacity),
			  history_entry_capacity_(history_entry_capacity), menu_entry_capacity_(menu_entry_capacity),
			  allow_payload_growth_(true)
		{
			public_state_records_.reserve(public_state_capacity_);
			history_arena_.reserve(history_entry_capacity_);
			menu_arena_.reserve(menu_entry_capacity_);
			rewind_order_scratch_.reserve(public_state_capacity_);
			rows_.reserve(row_capacity_);
		}
		std::size_t public_state_capacity_ = 0U;
		std::size_t row_capacity_ = 0U;
		std::size_t history_entry_capacity_ = 0U;
		std::size_t menu_entry_capacity_ = 0U;
		bool allow_payload_growth_ = false;
		bool overflowed_ = false;
		bool public_state_capacity_exhausted_ = false;
		bool row_capacity_exhausted_ = false;
		std::vector<MultiwayDiscoveryRecord> public_state_records_;
		std::vector<MultiwayPublicHistoryEntry> history_arena_;
		std::vector<MultiwayActionDescriptor> menu_arena_;
		std::vector<std::size_t> rewind_order_scratch_;
		mutable std::vector<MultiwayPublicStateDescriptor> compatibility_public_states_;
		mutable bool compatibility_public_states_current_ = false;
		std::vector<MultiwaySparseRowShape> rows_;
		std::uint64_t terminal_visits_ = 0U;
		std::uint64_t leaf_visits_ = 0U;
		std::uint64_t missing_lookup_requests_ = 0U;
	};

	namespace detail
	{
		inline constexpr std::size_t MULTIWAY_DISCOVERY_TOURNAMENT_STREAM_THRESHOLD = 4U;

		enum class MultiwayDiscoveryMergePath : std::uint8_t
		{
			Automatic,
			Reference,
			Tournament,
		};

#pragma pack(push, 8)
		struct MultiwayDiscoveryMergeScratch
		{
			std::vector<std::size_t> cursors;
			std::vector<std::size_t> tournament;

			void reserve(std::size_t stream_count)
			{
				cursors.reserve(stream_count);
				tournament.reserve(stream_count);
			}
		};
#pragma pack(pop)

		[[nodiscard]] MultiwayDiscoveryMergePath select_multiway_discovery_merge_path(
			std::size_t stream_count) noexcept;

#pragma pack(push, 8)
		struct MultiwayDiscoveryParentOrderScratch
		{
			std::vector<std::size_t> order;
			std::vector<std::size_t> parent_indexes;
			std::vector<std::uint32_t> depths;
			std::vector<std::uint8_t> colors;
			std::vector<std::size_t> stack;
		};
#pragma pack(pop)

		void merge_multiway_discovery_streams(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& public_states,
			std::vector<MultiwaySparseRowShape>& rows,
			std::vector<std::size_t>& cursors,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr);

		void merge_multiway_discovery_streams(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& public_states,
			std::vector<MultiwaySparseRowShape>& rows,
			MultiwayDiscoveryMergeScratch& scratch,
			MultiwayDiscoveryMergePath path = MultiwayDiscoveryMergePath::Automatic,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr);

		void build_multiway_parent_first_order(
			const std::vector<MultiwayPublicStateDescriptor>& candidates,
			const MultiwaySolverCoordinator& coordinator,
			MultiwayAdmissionDiagnostics& diagnostics,
			MultiwayDiscoveryParentOrderScratch& scratch);
	} // namespace detail

	/** Threshold, warmup, recovery, and exploration settings for pruning. */
#pragma pack(push, 8)
	struct MultiwayTraversalPruningConfig
	{
		bool enabled = false;
		std::uint64_t warmup_batches = 0;
		std::uint64_t recovery_interval_batches = 20;
		double exploration_probability = 0.05;
		double action_probability_threshold = 0.0;
		double regret_threshold = 0.0;

		/** Checks pruning thresholds and recovery interval. */
		void validate() const;
		/** Reports whether batch_number is a configured recovery batch. */
		[[nodiscard]] bool recovery_batch(std::uint64_t batch_number) const noexcept;
		/** Selects whether a below-threshold action is explored this batch. */
		[[nodiscard]] bool should_explore_action(
			std::uint64_t batch_number, bool below_threshold,
			bool immediate_terminal, bool river) const noexcept;
	};
#pragma pack(pop)

	// Bounded lazy traversal. It samples opponent and public-chance nodes,
	// enumerates traverser decisions, and stops at exact terminals or the typed
	// strategic leaf boundary.
	/** Runs one externally sampled traversal against coordinator-owned state. */
	class MultiwayRootExternalSamplingTraversal
	{
	public:
		/** Binds root, abstractions, providers, and depth/pruning limits. */
		MultiwayRootExternalSamplingTraversal(
			MultiwaySolverCoordinator& coordinator,
			const MultiwayRootSnapshot& root,
			const MultiwayActionAbstraction& action_abstraction,
			const MultiwayBucketRegistry& buckets,
			const MultiwayLeafEvaluator* leaf_evaluator = nullptr,
			std::uint32_t max_decision_depth = 1U,
			std::uint32_t max_public_chance_depth = 0U,
			const MultiwayBlueprintPolicyProvider* blueprint_policy = nullptr,
			const MultiwayFixedContinuationSelector* continuation_selector = nullptr,
			const MultiwayFutureBucketArtifact* future_bucket_artifact = nullptr,
			MultiwayTraversalPruningConfig pruning = {});

		/** Samples one trajectory and appends updates to caller-owned streams. */
		[[nodiscard]] bool run(
			PlayerId traverser,
			std::uint64_t trajectory_id,
			std::uint64_t seed,
			MultiwayWorkerDeltaStream& stream,
			double iteration_weight = 1.0,
			MultiwaySearchProfile* profile = nullptr,
			MultiwayContinuationDeltaStream* continuation_stream = nullptr,
			std::uint64_t batch_number = 0U,
			MultiwayBlueprintLookupAudit* lookup_audit = nullptr,
			std::vector<MultiwayActionDescriptor>* action_menu_scratch = nullptr,
			MultiwayDiscoveryStream* discovery_stream = nullptr,
			MultiwayTraversalScratch* traversal_scratch = nullptr,
			const MultiwayExternalCompactPages::ReadEpoch* external_read_epoch = nullptr) const;
		[[nodiscard]] MultiwayExternalCompactPages::ReadEpoch begin_external_read_epoch() const
		{
			return coordinator_->begin_external_read_epoch();
		}

		/** @brief Reserves variable-length traversal scratch before worker dispatch. */
		void prepare_scratch(MultiwayTraversalScratch& scratch) const;
		/** Maximum history count held by any discovered traversal state. */
		[[nodiscard]] std::size_t max_history_entries_per_state() const noexcept;

		/** Returns the optional selector used for continuation-policy choices. */
		[[nodiscard]] const MultiwayFixedContinuationSelector* continuation_selector() const noexcept
		{
			return continuation_selector_;
		}

		/** Returns the first acting seat at the root. */
		[[nodiscard]] PlayerId root_traverser() const noexcept
		{
			return root_->public_state.betting.current_player;
		}

		/** Selects a traverser seat deterministically from a trajectory id. */
		[[nodiscard]] PlayerId traverser_for_trajectory(
			std::uint64_t trajectory_id) const noexcept
		{
			return root_->seat_order[trajectory_id % root_->seat_order.size()];
		}

	private:
		struct TraversalContext;
		struct DecisionNodeContext;

		[[nodiscard]] bool prepare_decision_row(DecisionNodeContext& decision) const;
		void acquire_external_read_bucket(DecisionNodeContext& decision) const;
		void select_decision_strategy(DecisionNodeContext& decision) const;
		void build_decision_successors(DecisionNodeContext& decision) const;
		void adjust_decision_strategy_for_pruning(DecisionNodeContext& decision) const;
		[[nodiscard]] Value evaluate_decision_action(
			DecisionNodeContext& decision, std::size_t action) const;
		[[nodiscard]] Value evaluate_decision_actions(DecisionNodeContext& decision) const;
		[[nodiscard]] Value emit_decision_deltas(DecisionNodeContext& decision) const;

		[[nodiscard]] Value traverse_decision(
			const MultiwayTraversalFrame& state,
			std::uint32_t decision_depth,
			std::uint32_t public_chance_depth,
			std::size_t frame_index,
			TraversalContext& context) const;

		[[nodiscard]] Value traverse_public_chance(
			const MultiwayTraversalFrame& state,
			std::uint32_t decision_depth,
			std::uint32_t public_chance_depth,
			std::size_t frame_index,
			TraversalContext& context) const;

		[[nodiscard]] Value evaluate_leaf(
			const MultiwayTraversalFrame& state,
			TraversalContext& context) const;

		[[nodiscard]] bool run_with_scratch(
			PlayerId traverser,
			std::uint64_t trajectory_id,
			std::uint64_t seed,
			MultiwayWorkerDeltaStream& stream,
			double iteration_weight,
			MultiwaySearchProfile* profile,
			MultiwayContinuationDeltaStream* continuation_stream,
			std::uint64_t batch_number,
			MultiwayBlueprintLookupAudit* lookup_audit,
			std::vector<MultiwayActionDescriptor>* action_menu_scratch,
			MultiwayDiscoveryStream* discovery_stream,
			MultiwayTraversalScratch& traversal_scratch,
			const MultiwayExternalCompactPages::ReadEpoch* external_read_epoch) const;

		[[nodiscard]] bool run_with_local_scratch(
			PlayerId traverser,
			std::uint64_t trajectory_id,
			std::uint64_t seed,
			MultiwayWorkerDeltaStream& stream,
			double iteration_weight,
			MultiwaySearchProfile* profile,
			MultiwayContinuationDeltaStream* continuation_stream,
			std::uint64_t batch_number,
			MultiwayBlueprintLookupAudit* lookup_audit,
			std::vector<MultiwayActionDescriptor>* action_menu_scratch,
			MultiwayDiscoveryStream* discovery_stream,
			const MultiwayExternalCompactPages::ReadEpoch* external_read_epoch) const;

		MultiwaySolverCoordinator* coordinator_ = nullptr;
		const MultiwayRootSnapshot* root_ = nullptr;
		const MultiwayActionAbstraction* action_abstraction_ = nullptr;
		const MultiwayBucketRegistry* buckets_ = nullptr;
		const MultiwayLeafEvaluator* leaf_evaluator_ = nullptr;
		std::uint32_t max_decision_depth_ = 1U;
		std::uint32_t max_public_chance_depth_ = 0U;
		const MultiwayBlueprintPolicyProvider* blueprint_policy_ = nullptr;
		const MultiwayFixedContinuationSelector* continuation_selector_ = nullptr;
		const MultiwayFutureBucketArtifact* future_bucket_artifact_ = nullptr;
		MultiwayTraversalPruningConfig pruning_{};
		std::uint64_t range_model_identity_ = 0;
		MultiwayTerminalAdapter terminal_;
	};

	/** Trajectory, worker, admission, merge, and capacity outcomes for a batch. */
#pragma pack(push, 8)
	struct MultiwayRootBatchResult
	{
		std::uint64_t trajectories_attempted = 0;
		std::uint64_t trajectories_accepted = 0;
		std::uint64_t trajectories_discarded = 0;
		std::uint64_t delta_entries_merged = 0;
		std::uint64_t minimum_worker_trajectories = 0;
		std::uint64_t maximum_worker_trajectories = 0;
		std::uint64_t maximum_worker_delta_entries = 0;
		std::uint64_t total_peak_regret_delta_entries = 0;
		std::uint64_t total_peak_continuation_delta_entries = 0;
		std::uint64_t total_peak_delta_entries = 0;
		std::uint64_t generated_update_count = 0;
		std::uint64_t generated_discovery_public_state_count = 0;
		std::uint64_t generated_discovery_row_count = 0;
		// Wall elapsed for this runner call. Profile stage totals are inclusive and may overlap.
		std::uint64_t batch_elapsed_nanoseconds = 0U;
		// Disjoint coordinator wall phases; dispatch_wait overlaps worker-active totals.
		std::uint64_t prepare_phase_nanoseconds = 0U;
		std::uint64_t dispatch_wait_phase_nanoseconds = 0U;
		std::uint64_t collect_phase_nanoseconds = 0U;
		std::uint64_t validation_phase_nanoseconds = 0U;
		std::uint64_t finalize_phase_nanoseconds = 0U;
		std::uint64_t coordinator_admission_nanoseconds = 0;
		std::uint64_t coordinator_allocation_count = 0;
		std::uint64_t coordinator_allocated_bytes = 0;
		MultiwayAdmissionDiagnostics admission_diagnostics{};
		// Traversal time excluding worker delta sorting.
		std::uint64_t worker_active_nanoseconds = 0;
		std::uint64_t worker_wake_latency_nanoseconds = 0;
		std::uint64_t worker_cv_wait_nanoseconds = 0;
		std::uint64_t worker_scheduler_claim_nanoseconds = 0;
		std::uint64_t worker_completion_nanoseconds = 0;
		std::uint64_t worker_tail_idle_nanoseconds = 0;
		std::uint64_t minimum_worker_active_nanoseconds = 0;
		std::uint64_t maximum_worker_active_nanoseconds = 0;
		std::uint64_t coordinator_wait_nanoseconds = 0;
		// Coordinator wait not covered by the slowest worker's active interval.
		std::uint64_t barrier_wait_nanoseconds = 0;
		std::uint64_t coordinator_lock_wait_nanoseconds = 0;
		std::uint64_t delta_sort_nanoseconds = 0;
		std::uint64_t merge_nanoseconds = 0;
		// Attempted trajectories assigned to each worker; on a clean run these are completed.
		std::vector<std::uint64_t> worker_trajectory_counts;
		std::vector<std::uint64_t> worker_active_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_sort_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_wake_latency_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_cv_wait_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_scheduler_claim_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_completion_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_tail_idle_nanoseconds_by_worker;
		std::vector<std::uint64_t> worker_regret_delta_entries;
		std::vector<std::uint64_t> worker_continuation_delta_entries;
		std::vector<std::uint64_t> worker_discovery_public_state_counts;
		std::vector<std::uint64_t> worker_discovery_row_counts;
		std::vector<std::uint64_t> worker_allocation_counts;
		std::vector<std::uint64_t> worker_allocated_bytes;
		std::vector<std::uint32_t> worker_requested_processor;
		std::vector<std::uint32_t> worker_resolved_processor;
		std::vector<std::uint32_t> worker_requested_cpu_set;
		std::vector<std::uint32_t> worker_resolved_cpu_set;
		std::vector<std::uint32_t> worker_requested_physical_core;
		std::vector<std::uint32_t> worker_resolved_physical_core;
		std::vector<std::uint32_t> worker_requested_smt_sibling;
		std::vector<std::uint32_t> worker_resolved_smt_sibling;
		std::vector<std::uint32_t> worker_requested_cache_domain;
		std::vector<std::uint32_t> worker_resolved_cache_domain;
		std::vector<std::uint8_t> worker_migration_sampled;
		std::vector<std::uint8_t> worker_migration_detected;
		std::vector<std::uint64_t> worker_affinity_masks;
		std::vector<std::uint8_t> worker_affinity_succeeded;
		MultiwayWorkerPlacementPolicy placement_policy = MultiwayWorkerPlacementPolicy::OsDefault;
		bool affinity_requested = false;
		std::vector<MultiwaySearchProfileSnapshot> worker_profiles;
		MultiwaySearchProfileSnapshot profile{};
		MultiwayRunMetadata run{};
		bool regret_delta_capacity_exhausted = false;
		bool continuation_delta_capacity_exhausted = false;
		bool discovery_public_state_capacity_exhausted = false;
		bool discovery_row_capacity_exhausted = false;
		bool capacity_exhausted = false;
		bool discovery_capacity_exhausted = false;
		bool clean = false;
	};
#pragma pack(pop)

	/** Per-worker bounded capacities for regret, continuation, and discoveries. */
#pragma pack(push, 8)
	struct MultiwayWorkerStreamCapacities
	{
		std::size_t regret_delta_entries = 0U;
		std::size_t continuation_delta_entries = 0U;
		std::size_t discovery_public_states = 0U;
		std::size_t discovery_rows = 0U;
	};
#pragma pack(pop)

	// Deterministic root-only batch runner. Workers are kept logically separate
	// until coordinator merge; parallel dispatch can be introduced without
	// changing seeds, partitions, or merge order.
	/** Executes root trajectories and merges their worker streams deterministically. */
	class MultiwayRootBatchRunner
	{
	public:
		/** Builds workers with explicit placement and stream capacities. */
		MultiwayRootBatchRunner(
			MultiwayRootExternalSamplingTraversal traversal,
			MultiwaySolverCoordinator& coordinator,
			std::uint32_t worker_count,
			std::size_t worker_delta_capacity,
			MultiwaySearchProfileMode profile_mode,
			MultiwayWorkerPlacementConfig placement,
			bool immutable_epochs = false,
			MultiwaySchedulerMode scheduler_mode = MultiwaySchedulerMode::Fixed,
			std::uint32_t dynamic_chunk_size = MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE);
		/** Builds workers using the compatibility pin_workers configuration. */
		MultiwayRootBatchRunner(
			MultiwayRootExternalSamplingTraversal traversal,
			MultiwaySolverCoordinator& coordinator,
			std::uint32_t worker_count,
			std::size_t worker_delta_capacity,
			MultiwaySearchProfileMode profile_mode = MultiwaySearchProfileMode::Disabled,
			bool pin_workers = false,
			bool immutable_epochs = false,
			MultiwaySchedulerMode scheduler_mode = MultiwaySchedulerMode::Fixed,
			std::uint32_t dynamic_chunk_size = MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE);
		/** Builds workers with separate per-stream capacities and placement. */
		MultiwayRootBatchRunner(
			MultiwayRootExternalSamplingTraversal traversal,
			MultiwaySolverCoordinator& coordinator,
			std::uint32_t worker_count,
			MultiwayWorkerStreamCapacities capacities,
			MultiwaySearchProfileMode profile_mode,
			MultiwayWorkerPlacementConfig placement,
			bool immutable_epochs = false,
			MultiwaySchedulerMode scheduler_mode = MultiwaySchedulerMode::Fixed,
			std::uint32_t dynamic_chunk_size = MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE);
		/** Builds workers with separate capacities using the compatibility flag. */
		MultiwayRootBatchRunner(
			MultiwayRootExternalSamplingTraversal traversal,
			MultiwaySolverCoordinator& coordinator,
			std::uint32_t worker_count,
			MultiwayWorkerStreamCapacities capacities,
			MultiwaySearchProfileMode profile_mode = MultiwaySearchProfileMode::Disabled,
			bool pin_workers = false,
			bool immutable_epochs = false,
			MultiwaySchedulerMode scheduler_mode = MultiwaySchedulerMode::Fixed,
			std::uint32_t dynamic_chunk_size = MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE);
		/** Stops and joins worker threads. */
		~MultiwayRootBatchRunner();

		MultiwayRootBatchRunner(const MultiwayRootBatchRunner&) = delete;
		MultiwayRootBatchRunner& operator=(const MultiwayRootBatchRunner&) = delete;

		/** Runs a bounded trajectory batch and returns detailed batch telemetry. */
		[[nodiscard]] MultiwayRootBatchResult run(
			std::uint64_t first_trajectory_id,
			std::uint64_t trajectory_count,
			std::uint64_t seed,
			double iteration_weight = 1.0,
			std::chrono::steady_clock::time_point deadline =
				std::chrono::steady_clock::time_point::max());
		/** Returns active-worker completions for the current or most recent batch. */
		[[nodiscard]] std::size_t completed_worker_count() const noexcept
		{
			return completed_workers_.load(std::memory_order_acquire);
		}
		[[nodiscard]] std::uint32_t dynamic_chunk_size() const noexcept { return dynamic_chunk_size_; }
		[[nodiscard]] MultiwaySchedulerMode scheduler_mode() const noexcept { return scheduler_mode_; }
		/** Returns per-worker and shared runner memory accounting. */
		[[nodiscard]] MultiwayRootBatchMemorySnapshot memory_snapshot() const noexcept;
		void set_batch_number(std::uint64_t batch_number) noexcept { active_batch_number_ = batch_number; }

	private:
		struct BatchRunContext;

		void prepare_batch_run(
			BatchRunContext& context,
			std::uint64_t first_trajectory_id,
			std::uint64_t trajectory_count,
			std::uint64_t seed,
			double iteration_weight,
			std::chrono::steady_clock::time_point deadline);
		void dispatch_batch(BatchRunContext& context);
		void wait_for_batch_workers();
		void collect_worker_counters(BatchRunContext& context);
		[[nodiscard]] bool assemble_worker_result(BatchRunContext& context);
		[[nodiscard]] bool admit_discovery(BatchRunContext& context);
		void merge_batch_deltas(BatchRunContext& context);
		void finalize_batch_result(BatchRunContext& context);
		void worker_loop(std::size_t worker_index);

#pragma pack(push, 8)
		struct alignas(64) WorkerScratch
		{
			explicit WorkerScratch(
				std::size_t worker_index,
				MultiwayWorkerStreamCapacities capacities,
				const MultiwayRootExternalSamplingTraversal& traversal)
				: stream(worker_index, capacities.regret_delta_entries), continuation_stream(worker_index, capacities.continuation_delta_entries),
				  discovery(
					  capacities.discovery_public_states, capacities.discovery_rows,
					  multiway_discovery_history_capacity(
						  capacities.discovery_public_states,
						  traversal.max_history_entries_per_state()),
					  multiway_discovery_menu_capacity(capacities.discovery_public_states))
			{
				action_menu_scratch.reserve(MULTIWAY_MAX_TRAVERSAL_ACTIONS + 8U);
				traversal.prepare_scratch(traversal_scratch);
			}

			MultiwayWorkerDeltaStream stream;
			MultiwayContinuationDeltaStream continuation_stream;
			MultiwayDiscoveryStream discovery;
			std::uint64_t attempted = 0;
			std::uint64_t accepted = 0;
			std::uint64_t discarded = 0;
			std::uint64_t active_nanoseconds = 0;
			std::uint64_t sort_nanoseconds = 0;
			std::uint64_t wake_latency_nanoseconds = 0;
			std::uint64_t cv_wait_nanoseconds = 0;
			std::uint64_t scheduler_claim_nanoseconds = 0;
			std::uint64_t completion_nanoseconds = 0;
			std::uint64_t completion_timestamp_nanoseconds = 0;
			std::uint64_t tail_idle_nanoseconds = 0;
			std::uint64_t peak_regret_delta_entries = 0;
			std::uint64_t peak_continuation_delta_entries = 0;
			std::uint64_t peak_discovery_public_state_count = 0;
			std::uint64_t peak_discovery_row_count = 0;
			std::uint32_t resolved_processor = 0U;
			MultiwayWorkerTopologyRecord requested_placement{};
			MultiwayWorkerTopologyRecord resolved_placement{};
			bool migration_sampled = false;
			bool migration_detected = false;
			std::uint64_t affinity_mask = 0U;
			std::uint32_t requested_processor = 0xffffffffU;
			bool affinity_succeeded = false;
			MultiwayAllocationProbe allocation_probe;
			std::vector<MultiwayActionDescriptor> action_menu_scratch;
			MultiwayTraversalScratch traversal_scratch;
			MultiwaySearchProfile profile{};

			void reset(MultiwaySearchProfileMode profile_mode) noexcept
			{
				stream.rewind(0U);
				stream.clear_capacity_exhaustion();
				continuation_stream.rewind(0U);
				continuation_stream.clear_capacity_exhaustion();
				discovery.rewind();
				attempted = 0;
				accepted = 0;
				discarded = 0;
				active_nanoseconds = 0;
				sort_nanoseconds = 0;
				wake_latency_nanoseconds = 0;
				cv_wait_nanoseconds = 0;
				scheduler_claim_nanoseconds = 0;
				completion_nanoseconds = 0;
				completion_timestamp_nanoseconds = 0;
				tail_idle_nanoseconds = 0;
				peak_regret_delta_entries = 0;
				peak_continuation_delta_entries = 0;
				peak_discovery_public_state_count = 0;
				peak_discovery_row_count = 0;
				resolved_placement = {};
				migration_sampled = false;
				migration_detected = false;
				allocation_probe.reset();
				profile.reset(profile_mode);
			}
		};
#pragma pack(pop)
		static_assert(alignof(WorkerScratch) == 64, "WorkerScratch must remain cache-line aligned");

		MultiwayRootExternalSamplingTraversal traversal_;
		MultiwaySolverCoordinator* coordinator_ = nullptr;
		std::uint32_t worker_count_ = 0;
		MultiwayWorkerStreamCapacities stream_capacities_{};
		MultiwaySearchProfileMode profile_mode_ = MultiwaySearchProfileMode::Disabled;
		MultiwayWorkerPlacementConfig placement_config_{};
		MultiwayWorkerTopologyInventory placement_inventory_{};
		MultiwayWorkerPlacementPlan placement_plan_{};
		bool immutable_epochs_ = false;
		MultiwaySchedulerMode scheduler_mode_ = MultiwaySchedulerMode::Fixed;
		std::uint32_t dynamic_chunk_size_ = MULTIWAY_DYNAMIC_SCHEDULER_CHUNK_SIZE;
		std::vector<WorkerScratch> worker_scratch_;
		std::vector<const MultiwayWorkerDeltaStream*> worker_stream_views_;
		std::vector<const MultiwayContinuationDeltaStream*> continuation_stream_views_;
		std::vector<const MultiwayDiscoveryStream*> discovery_stream_views_;
		detail::MultiwayDiscoveryMergeScratch discovery_merge_scratch_;
		std::vector<MultiwayPublicStateDescriptor> discovery_public_states_;
		std::vector<MultiwaySparseRowShape> discovery_rows_;
		detail::MultiwayDiscoveryParentOrderScratch admission_order_scratch_;
		std::vector<MultiwayWorkerBatch> worker_batches_;
		std::vector<std::thread> threads_;
		std::vector<std::unique_ptr<std::condition_variable>> worker_work_cvs_;
		std::vector<std::uint16_t> worker_affinity_groups_;
		std::vector<std::uint64_t> worker_affinity_masks_;
		std::vector<std::uint32_t> worker_affinity_processors_;
		std::mutex pool_mutex_;
		std::condition_variable completion_cv_;
		std::uint64_t notification_timestamp_nanoseconds_ = 0U;
		std::atomic<std::uint64_t> batch_completion_timestamp_nanoseconds_{ 0U };
		bool stop_workers_ = false;
		bool batch_active_ = false;
		std::uint64_t batch_generation_ = 0U;
		std::atomic<std::size_t> completed_workers_{ 0U };
		std::size_t active_batch_count_ = 0U;
		std::uint64_t active_trajectory_count_ = 0U;
		std::size_t active_chunk_count_ = 0U;
		std::atomic<std::size_t> next_dynamic_chunk_{ 0U };
		std::uint64_t active_first_trajectory_id_ = 0U;
		std::uint64_t active_seed_ = 0U;
		std::uint64_t active_batch_number_ = 0U;
		double active_iteration_weight_ = 1.0;
		std::chrono::steady_clock::time_point active_deadline_ =
			std::chrono::steady_clock::time_point::max();
		std::atomic<bool> cancelled_{ false };
		std::exception_ptr worker_error_;
	};

} // namespace texas::solver::multiway
