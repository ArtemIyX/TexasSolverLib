#pragma once

/** @file
 * Multiway model identities, public catalog, sparse storage, and coordinator APIs.
 */

#include "core/atomic_publish.hpp"
#include "games/multiway_fixed.hpp"
#include "games/multiway_private.hpp"
#include "games/multiway_state.hpp"
#include "solver/multiway/engine/multiway_cfr.hpp"
#include "solver/multiway/engine/multiway_scheduler.hpp"
#include "solver/multiway/engine/multiway_external_observer.hpp"
#include "solver/multiway/engine/multiway_external_storage.hpp"

#include <cstddef>
#include <cstdint>
#include <array>
#include <deque>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <optional>
#include <vector>

namespace texas::solver::multiway
{

	class MultiwayCompactStorage;
	class MultiwayExternalTrainingStorage;
	class MultiwayExternalRowBinding;
	struct MultiwayMemoryComponent;
	struct MultiwayPublicCatalogMemorySnapshot;
	struct MultiwaySparseStorageMemorySnapshot;
	struct MultiwayCoordinatorMemorySnapshot;
	struct MultiwayRootBatchMemorySnapshot;

	class MultiwayTerminalAdapter;
	struct MultiwayAdmissionDiagnostics;

	// Stable numeric identities are assigned by the coordinator. Zero is reserved
	// as an invalid identity so an omitted id cannot become a storage key.
	/** Stable coordinator-assigned identifier for a canonical public state. */
#pragma pack(push, 8)
	struct MultiwayPublicStateId
	{
		std::uint64_t value = 0;

		constexpr bool operator==(const MultiwayPublicStateId& other) const noexcept
		{
			return value == other.value;
		}
		constexpr bool operator!=(const MultiwayPublicStateId& other) const noexcept
		{
			return !(*this == other);
		}
		constexpr bool operator<(const MultiwayPublicStateId& other) const noexcept
		{
			return value < other.value;
		}
	};
#pragma pack(pop)

	/** Public-state and acting-seat identity used to address a solver row. */
#pragma pack(push, 8)
	struct MultiwayInfosetId
	{
		MultiwayPublicStateId public_state{};
		core::PlayerId seat = -1;

		constexpr bool operator==(const MultiwayInfosetId& other) const noexcept
		{
			return public_state == other.public_state && seat == other.seat;
		}
		constexpr bool operator!=(const MultiwayInfosetId& other) const noexcept
		{
			return !(*this == other);
		}
		constexpr bool operator<(const MultiwayInfosetId& other) const noexcept
		{
			if (seat != other.seat)
				return seat < other.seat;
			return public_state < other.public_state;
		}
	};
#pragma pack(pop)

	/** Exact action-menu entry, including its resulting street contribution. */
#pragma pack(push, 8)
	struct MultiwayActionDescriptor
	{
		MultiwayAction action = MultiwayAction::Fold;
		std::uint32_t action_index = 0;
		// Exact acting-seat street contribution after this action. This is
		// required for every action, including Fold, Check, Call, and AllIn.
		int target_street_contribution = 0;
		std::uint64_t action_menu_id = 0;

		constexpr bool operator==(const MultiwayActionDescriptor& other) const noexcept
		{
			return action == other.action && action_index == other.action_index && target_street_contribution == other.target_street_contribution && action_menu_id == other.action_menu_id;
		}
		constexpr bool operator!=(const MultiwayActionDescriptor& other) const noexcept
		{
			return !(*this == other);
		}
	};
#pragma pack(pop)

	/** One actor and action pair in a public betting history. */
#pragma pack(push, 8)
	struct MultiwayPublicHistoryEntry
	{
		core::PlayerId actor = -1;
		MultiwayActionDescriptor action{};

		constexpr bool operator==(const MultiwayPublicHistoryEntry& other) const noexcept
		{
			return actor == other.actor && action == other.action;
		}
	};
#pragma pack(pop)

	// The known board and its deterministic chance boundary.  `remaining_board_cards`
	// prevents a root from silently relying on a caller-selected runout length.
#pragma pack(push, 8)
	struct MultiwayBoardRunoutState
	{
		std::uint8_t remaining_board_cards = 2;
		bool chance_only_runout = false;

		constexpr bool operator==(const MultiwayBoardRunoutState& other) const noexcept
		{
			return remaining_board_cards == other.remaining_board_cards && chance_only_runout == other.chance_only_runout;
		}
		constexpr bool operator!=(const MultiwayBoardRunoutState& other) const noexcept
		{
			return !(*this == other);
		}
	};
#pragma pack(pop)

	// Side-pot settlement follows the existing terminal layer's cyclic seat-id
	// order, beginning at `odd_chip_first_seat`.  Seat order for transitions is
	// intentionally separate from this legacy settlement convention.
	/** Odd-chip settlement order used when dividing tied pots. */
	enum class MultiwayOddChipRule : std::uint8_t
	{
		AscendingSeatIdFromFirstSeat,
	};

	// A stable action abstraction is identified by its coordinator-assigned menu
	// id together with the version that produced its target sizes.
	/** Action-menu id paired with the abstraction version that produced it. */
#pragma pack(push, 8)
	struct MultiwayActionAbstractionIdentity
	{
		std::uint64_t menu_id = 0;
		std::uint64_t version = 0;

		constexpr bool operator==(const MultiwayActionAbstractionIdentity& other) const noexcept
		{
			return menu_id == other.menu_id && version == other.version;
		}
	};
#pragma pack(pop)

	/** Type of transition that connects a public state to its parent. */
	enum class MultiwayPublicParentEdgeKind : std::uint8_t
	{
		None,
		BettingAction,
		BoardChance,
		StreetTransition,
	};

	// Typed incoming edge for a coordinator-admitted public state. Only the
	// payload matching `kind` is consumed: action, dealt_card, or next board.
#pragma pack(push, 8)
	struct MultiwayPublicParentEdge
	{
		MultiwayPublicParentEdgeKind kind = MultiwayPublicParentEdgeKind::None;
		MultiwayActionDescriptor action{};
		std::uint8_t dealt_card = 0;
		// A preflop-to-flop chance edge deals a canonical sorted three-card
		// combination. Turn and river edges contain one card.
		std::vector<std::uint8_t> dealt_cards;
		std::vector<std::uint8_t> transition_board;
	};
#pragma pack(pop)

	// This descriptor is the canonical public object admitted by the coordinator.
	// It intentionally contains no private cards, ranges, or mutable policy data.
	/** Canonical public-only state accepted into the solver catalog. */
#pragma pack(push, 8)
	struct MultiwayPublicStateDescriptor
	{
		MultiwayPublicStateId id{};
		MultiwayPublicStateId parent_id{};
		MultiwayPublicParentEdge incoming_edge{};
		std::uint64_t canonical_history_id = 0;
		MultiwayBettingSnapshot betting{};
		std::vector<std::uint8_t> board;
		MultiwayBoardRunoutState board_runout{};
		std::vector<MultiwayPublicHistoryEntry> history;
		std::vector<MultiwayActionDescriptor> legal_actions;
	};
#pragma pack(pop)

#pragma pack(push, 8)
	struct MultiwayPackedBetting
	{
		std::array<int, 6U> stacks{};
		std::array<int, 6U> contributions{};
		std::array<int, 6U> street_contributions{};
		std::array<std::uint8_t, 6U> folded{};
		std::array<std::uint8_t, 6U> all_in{};
		std::array<std::uint8_t, 6U> may_raise{};
		std::array<std::uint8_t, 6U> pending{};
		std::array<std::uint8_t, 6U> has_acted{};
		std::array<int, 6U> bet_faced_when_acted{};
		std::uint8_t seat_count = 0U;
		core::PlayerId current_player = -1;
		core::PlayerId last_aggressor = -1;
		int current_bet = 0;
		int last_full_raise_size = 0;
		int big_blind = 0;
		core::Street street = core::Street::Flop;
	};
#pragma pack(pop)

	/** Fixed-width catalog representation of a public-state descriptor. */
#pragma pack(push, 8)
	struct MultiwayPackedPublicNode
	{
		MultiwayPublicStateId id{};
		MultiwayPublicStateId parent_id{};
		std::uint64_t canonical_history_id = 0U;
		MultiwayPackedBetting betting{};
		std::array<std::uint8_t, 5U> board{};
		std::uint8_t board_count = 0U;
		MultiwayBoardRunoutState board_runout{};
		MultiwayPublicParentEdgeKind incoming_kind = MultiwayPublicParentEdgeKind::None;
		MultiwayActionDescriptor incoming_action{};
		core::PlayerId incoming_actor = -1;
		std::uint8_t dealt_card = 0U;
		std::array<std::uint8_t, 3U> dealt_cards{};
		std::uint8_t dealt_card_count = 0U;
		std::array<std::uint8_t, 5U> transition_board{};
		std::uint8_t transition_board_count = 0U;
		std::uint32_t legal_menu_handle = 0U;
	};
#pragma pack(pop)

	/** Non-owning packed view of a public state's legal action menu. */
#pragma pack(push, 8)
	struct MultiwayPackedMenuView
	{
		const MultiwayActionDescriptor* actions = nullptr;
		std::uint8_t action_count = 0U;
		std::uint64_t action_menu_id = 0U;
	};
#pragma pack(pop)

	// Append-only fixed-node public catalog. Dynamic descriptors are recreated
	// only at cold API/checkpoint boundaries.
	/** Owns canonical public states, action menus, and their packed indexes. */
	class MultiwayPublicCatalog
	{
	public:
		// Non-owning checkpoint access. These views are valid only while the
		// coordinator's exclusive checkpoint lease is held.
		/** Returns a packed node view while the coordinator checkpoint lease is held. */
		[[nodiscard]] const MultiwayPackedPublicNode* checkpoint_node_at(
			std::size_t index) const noexcept
		{
			return index < nodes_.size() ? &nodes_[index] : nullptr;
		}
		[[nodiscard]] const MultiwayPackedPublicNode* checkpoint_node(
			MultiwayPublicStateId id) const noexcept;
		[[nodiscard]] std::size_t checkpoint_node_count() const noexcept { return nodes_.size(); }
		/** Creates a catalog with the configured public-state capacity. */
		explicit MultiwayPublicCatalog(std::size_t max_nodes = 0U);

		void clear() noexcept;
		/** Validates and admits one canonical state and its legal menu. */
		void admit(
			const MultiwayPublicStateDescriptor& state,
			std::uint64_t* index_insertion_nanoseconds = nullptr,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr);
		/** Validates and admits a batch using its sorted new-state flags. */
		void admit_batch(
			const std::vector<MultiwayPublicStateDescriptor>& states,
			const std::vector<std::uint8_t>& new_state_flags,
			std::uint64_t* index_insertion_nanoseconds = nullptr,
			std::uint64_t* menu_lookup_nanoseconds = nullptr,
			std::uint64_t* index_merge_nanoseconds = nullptr,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr,
			const std::vector<std::uint64_t>* validated_menu_keys = nullptr,
			std::vector<std::uint32_t>* resolved_menu_handles = nullptr);
		/** Tests whether an id exists in the packed catalog. */
		[[nodiscard]] bool contains(MultiwayPublicStateId id) const noexcept;
		// Valid while the coordinator's immutable epoch is held by its export
		// lease. This view never reconstructs or allocates a descriptor.
		/** Returns a non-owning legal-menu view for a catalog state. */
		[[nodiscard]] MultiwayPackedMenuView packed_menu(MultiwayPublicStateId id) const noexcept;
		/** Reconstructs a dynamic descriptor from packed state and menu data. */
		[[nodiscard]] bool reconstruct(MultiwayPublicStateId id, MultiwayPublicStateDescriptor& output) const;
		void export_descriptors(std::vector<MultiwayPublicStateDescriptor>& output) const;
		[[nodiscard]] std::size_t size() const noexcept { return nodes_.size(); }
		[[nodiscard]] std::size_t memory_bytes() const noexcept;
		[[nodiscard]] MultiwayPublicCatalogMemorySnapshot memory_snapshot() const noexcept;
		// Packs a validated descriptor without requiring an in-memory catalog.
		// External catalogs persist their action menu separately, so handle zero
		// is the canonical packed form for that backend.
		[[nodiscard]] static MultiwayPackedPublicNode pack_node(
			const MultiwayPublicStateDescriptor& state,
			std::uint32_t menu_handle = 0U,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr) noexcept;

	private:
		friend class MultiwaySolverCoordinator;
#pragma pack(push, 8)
		struct IndexEntry
		{
			MultiwayPublicStateId id{};
			std::size_t node_index = 0U;
		};
#pragma pack(pop)
#pragma pack(push, 8)
		struct MenuIndexEntry
		{
			std::uint64_t canonical_menu_id = 0U;
			std::uint32_t menu_handle = 0U;
		};
#pragma pack(pop)
#pragma pack(push, 8)
		struct PendingMenuIndexEntry
		{
			std::uint64_t canonical_menu_id = 0U;
			std::uint32_t pending_menu_index = 0U;
		};
#pragma pack(pop)

		[[nodiscard]] std::size_t find_menu(const std::vector<MultiwayActionDescriptor>& menu) const noexcept;
		[[nodiscard]] std::size_t find_menu_by_key(
			const std::vector<MultiwayActionDescriptor>& menu,
			std::uint64_t canonical_menu_id,
			MultiwayAdmissionDiagnostics* diagnostics = nullptr,
			std::uint64_t* index_lookup_nanoseconds = nullptr,
			std::uint64_t* equality_nanoseconds = nullptr) const noexcept;
		[[nodiscard]] static std::uint64_t menu_key(const std::vector<MultiwayActionDescriptor>& menu) noexcept;
		void validate_menu_index_debug() const noexcept;
		void classify_new_states(
			const std::vector<MultiwayPublicStateDescriptor>& states,
			std::vector<std::uint8_t>& new_state_flags,
			std::vector<const MultiwayPackedPublicNode*>& existing_nodes) const;
		[[nodiscard]] const MultiwayPackedPublicNode* node(MultiwayPublicStateId id) const noexcept;
		[[nodiscard]] bool compatible_with_descriptor(
			const MultiwayPackedPublicNode* packed,
			const MultiwayPublicStateDescriptor& candidate) const noexcept;
		[[nodiscard]] bool compatible_with_descriptor(
			MultiwayPublicStateId id,
			const MultiwayPublicStateDescriptor& candidate) const noexcept;

		std::size_t max_nodes_ = 0U;
		std::vector<MultiwayPackedPublicNode> nodes_;
		std::vector<IndexEntry> index_;
		std::vector<std::vector<MultiwayActionDescriptor>> menus_;
		std::vector<MenuIndexEntry> menu_index_;
		std::vector<std::vector<MultiwayActionDescriptor>> batch_pending_menus_;
		std::vector<std::uint64_t> batch_menu_keys_;
		std::vector<std::uint32_t> batch_menu_handles_;
		std::vector<std::uint32_t> batch_pending_menu_indexes_;
		std::vector<IndexEntry> batch_pending_index_;
		std::vector<IndexEntry> batch_merged_index_;
		std::vector<PendingMenuIndexEntry> batch_pending_menu_index_;
		std::vector<MenuIndexEntry> batch_merged_menu_index_;
	};

	// The complete public/private root needed by a future traversal. It is copied
	// into MultiwaySolveRequest and then exposed only through const accessors.
	/** Immutable root state and model metadata required to start traversal. */
#pragma pack(push, 8)
	struct MultiwayRootSnapshot
	{
		MultiwayPublicStateDescriptor public_state;
		MultiwayInfosetId root_infoset{};
		std::uint32_t root_bucket = 0;
		// Resolver roots use the canonical private-hand id instead of a model bucket.
		bool root_uses_exact_private_hand = false;
		std::vector<core::PlayerId> seat_order;
		// First actionable seat after a non-runout street transition.  This makes
		// future transition ownership deterministic instead of caller-selected.
		core::PlayerId next_street_first_seat = 0;
		core::PlayerId odd_chip_first_seat = -1;
		MultiwayOddChipRule odd_chip_rule = MultiwayOddChipRule::AscendingSeatIdFromFirstSeat;
		// Rake is immutable root/model metadata, including explicit zero rake.
		games::multiway::MultiwayRakePolicy rake_policy = games::multiway::MultiwayRakePolicy::explicit_zero();
		MultiwayPrivateConfig private_ranges{};
		std::uint64_t action_abstraction_version = 0;
		std::uint64_t leaf_model_version = 0;
		// Terminal settlement is chips. The adapter converts utility values once
		// at this root boundary; unsupported normalizations are rejected.
		MultiwayValueUnits value_units = MultiwayValueUnits::Chips;

		/** Checks root betting, seat, board, ranges, and model metadata. */
		void validate() const;

		[[nodiscard]] std::uint64_t action_menu_id() const noexcept
		{
			return public_state.legal_actions.empty() ? 0 : public_state.legal_actions.front().action_menu_id;
		}
		[[nodiscard]] MultiwayActionAbstractionIdentity action_abstraction_identity() const noexcept
		{
			return { action_menu_id(), action_abstraction_version };
		}
		[[nodiscard]] std::uint64_t terminal_model_identity() const noexcept
		{
			return leaf_model_version ^ rake_policy.identity();
		}
	};
#pragma pack(pop)

	/** Capacity, worker, backend, and external-store settings for one solve. */
#pragma pack(push, 8)
	struct MultiwaySolverLimits
	{
		enum class StorageBackend : std::uint8_t
		{
			Float64Reference,
			CompactInt32,
			ExternalCompactInt32
		};
		struct ExternalStorage
		{
			std::filesystem::path directory;
			// Optional logical path used for checkpoint/model identity while I/O uses directory.
			std::filesystem::path identity_directory;
			std::uint64_t public_catalog_cache_bytes = 0U;
			std::uint64_t row_page_cache_bytes = 0U;
			std::uint64_t maximum_wal_bytes = 0U;
			std::uint64_t segment_target_bytes = 0U;
			std::uint32_t compaction_fan_in = 0U;
			std::uint64_t compaction_scratch_bytes = 0U;
			std::uint64_t disk_reserve_bytes = 0U;
			bool synchronous_durability = true;
			std::uint32_t disk_amplification_limit = 0U;
			bool negative_row_cache_enabled = true;
			bool profile_external_row_lookups = false;
			bool profile_external_row_lookup_detail = false;
		};
		std::uint64_t seed = 1;
		std::uint32_t worker_count = 1;
		std::uint32_t trajectories_per_batch = 1;
		std::size_t max_public_states = 0;
		std::size_t max_sparse_rows = 0;
		std::size_t max_sparse_values = 0;
		std::size_t max_worker_delta_entries = 0;
		std::uint32_t max_batches = 64;
		StorageBackend storage_backend = StorageBackend::Float64Reference;
		std::uint32_t compact_page_width = 16U;
		ExternalStorage external_storage{};
		// Per-worker bounded discovery entries. Zero preserves callers that do
		// not enable immutable discovery epochs.
		std::size_t max_discovery_entries = 0;
		// Explicit per-worker stream capacities. A zero value falls back to the
		// corresponding legacy aggregate field above.
		std::size_t max_regret_delta_entries_per_worker = 0;
		std::size_t max_continuation_delta_entries_per_worker = 0;
		std::size_t max_discovery_public_states_per_worker = 0;
		std::size_t max_discovery_rows_per_worker = 0;

		/** Checks compatible backend, capacity, worker, and external settings. */
		void validate() const;
		[[nodiscard]] std::size_t regret_delta_capacity() const noexcept
		{
			return max_regret_delta_entries_per_worker != 0U
				? max_regret_delta_entries_per_worker
				: max_worker_delta_entries;
		}
		[[nodiscard]] std::size_t continuation_delta_capacity() const noexcept
		{
			return max_continuation_delta_entries_per_worker != 0U
				? max_continuation_delta_entries_per_worker
				: max_worker_delta_entries;
		}
		[[nodiscard]] std::size_t discovery_public_state_capacity() const noexcept
		{
			return max_discovery_public_states_per_worker != 0U
				? max_discovery_public_states_per_worker
				: max_discovery_entries;
		}
		[[nodiscard]] std::size_t discovery_row_capacity() const noexcept
		{
			return max_discovery_rows_per_worker != 0U
				? max_discovery_rows_per_worker
				: max_discovery_entries;
		}
	};
#pragma pack(pop)

	// Immutable boundary input. Traversal must treat this request as a batch
	// snapshot and cannot mutate the caller's root, ranges, or policy metadata.
	/** Validated immutable request passed to solver traversal and coordination. */
	class MultiwaySolveRequest
	{
	public:
		/** Validates and captures root, CFR, limits, and compiled private ranges. */
		MultiwaySolveRequest(
			MultiwayRootSnapshot root,
			MultiwayCFRConfig cfr_config,
			MultiwaySolverLimits limits = {});

		[[nodiscard]] const MultiwayRootSnapshot& root() const noexcept { return root_; }
		[[nodiscard]] const MultiwayCFRConfig& cfr_config() const noexcept { return cfr_config_; }
		[[nodiscard]] const MultiwaySolverLimits& limits() const noexcept { return limits_; }
		[[nodiscard]] const MultiwayPrivateRangeFeasibilityResult& private_range_feasibility() const noexcept
		{
			return private_range_feasibility_;
		}
		[[nodiscard]] const MultiwayCompiledPrivateRanges& compiled_private_ranges() const noexcept
		{
			return *compiled_private_ranges_;
		}

	private:
		MultiwayRootSnapshot root_;
		MultiwayCFRConfig cfr_config_;
		MultiwaySolverLimits limits_;
		MultiwayPrivateRangeFeasibilityResult private_range_feasibility_{};
		std::optional<MultiwayCompiledPrivateRanges> compiled_private_ranges_;
	};

#pragma pack(push, 8)
	struct MultiwaySparseRowShape
	{
		MultiwayInfosetId infoset{};
		std::uint32_t bucket_count = 0;
		std::uint8_t action_count = 0;
	};
#pragma pack(pop)

#pragma pack(push, 8)
	struct MultiwaySparseRowMetadata
	{
		MultiwaySparseRowShape shape{};
		std::size_t regret_offset = 0;
		std::size_t strategy_sum_offset = 0;

		[[nodiscard]] std::size_t value_count() const noexcept;
	};
#pragma pack(pop)

	/** Row shapes and floating-point or compact accumulator checkpoint data. */
#pragma pack(push, 8)
	struct MultiwaySparseStorageCheckpoint
	{
		struct ActivePage
		{
			MultiwayInfosetId infoset{};
			std::uint32_t page_index = 0U;
		};

		std::vector<MultiwaySparseRowShape> shapes;
		std::vector<ActivePage> active_pages;
		// Compact backend values are serialized in page/storage order so restore
		// does not round-trip large uint64 strategy masses through double.
		std::vector<std::int32_t> compact_regrets;
		std::vector<std::uint64_t> compact_strategy_masses;
		std::vector<double> regrets;
		std::vector<double> strategy_sums;
	};
#pragma pack(pop)

	// Runtime-only checkpoint diagnostics. These fields are not serialized or
	// included in the checkpoint payload hash.
	/** Runtime-only timing, size, and publication diagnostics for checkpointing. */
#pragma pack(push, 8)
	struct MultiwayCheckpointTelemetry
	{
		std::uint64_t snapshot_lock_wait_nanoseconds = 0U;
		std::uint64_t public_catalog_export_nanoseconds = 0U;
		std::uint64_t compact_storage_export_nanoseconds = 0U;
		std::uint64_t canonicalization_nanoseconds = 0U;
		std::uint64_t validation_nanoseconds = 0U;
		std::uint64_t payload_hash_nanoseconds = 0U;
		std::uint64_t binary_encoding_write_nanoseconds = 0U;
		std::uint64_t stream_close_or_flush_nanoseconds = 0U;
		std::uint64_t atomic_publication_nanoseconds = 0U;
		core::AtomicPublishMode atomic_publication_mode = core::AtomicPublishMode::Unknown;
		std::uint64_t public_state_bytes = 0U;
		std::uint64_t row_shape_bytes = 0U;
		std::uint64_t regret_bytes = 0U;
		std::uint64_t strategy_sum_bytes = 0U;
		std::uint64_t late_window_baseline_bytes = 0U;

		void accumulate(const MultiwayCheckpointTelemetry& other) noexcept
		{
			snapshot_lock_wait_nanoseconds += other.snapshot_lock_wait_nanoseconds;
			public_catalog_export_nanoseconds += other.public_catalog_export_nanoseconds;
			compact_storage_export_nanoseconds += other.compact_storage_export_nanoseconds;
			canonicalization_nanoseconds += other.canonicalization_nanoseconds;
			validation_nanoseconds += other.validation_nanoseconds;
			payload_hash_nanoseconds += other.payload_hash_nanoseconds;
			binary_encoding_write_nanoseconds += other.binary_encoding_write_nanoseconds;
			stream_close_or_flush_nanoseconds += other.stream_close_or_flush_nanoseconds;
			atomic_publication_nanoseconds += other.atomic_publication_nanoseconds;
			if (other.atomic_publication_mode != core::AtomicPublishMode::Unknown)
				atomic_publication_mode = other.atomic_publication_mode;
			public_state_bytes = public_state_bytes > other.public_state_bytes ? public_state_bytes : other.public_state_bytes;
			row_shape_bytes = row_shape_bytes > other.row_shape_bytes ? row_shape_bytes : other.row_shape_bytes;
			regret_bytes = regret_bytes > other.regret_bytes ? regret_bytes : other.regret_bytes;
			strategy_sum_bytes = strategy_sum_bytes > other.strategy_sum_bytes ? strategy_sum_bytes : other.strategy_sum_bytes;
			late_window_baseline_bytes = late_window_baseline_bytes > other.late_window_baseline_bytes ? late_window_baseline_bytes : other.late_window_baseline_bytes;
		}
	};
#pragma pack(pop)

#pragma pack(push, 8)
	struct MultiwayCoordinatorCheckpoint
	{
		std::vector<MultiwayPublicStateDescriptor> public_states;
		MultiwaySparseStorageCheckpoint storage;
		std::uint64_t terminal_visits = 0U;
		std::uint64_t leaf_visits = 0U;
		std::uint64_t missing_lookup_requests = 0U;
		std::uint64_t last_merged_stream_fingerprint = 0U;
		std::array<std::uint64_t, 4> street_visits{};
		MultiwayCheckpointTelemetry telemetry{};
		[[nodiscard]] MultiwayMemoryComponent memory_snapshot() const noexcept;
	};
#pragma pack(pop)

	// Coordinator-owned sparse rows. Values are action-major: [action][bucket].
	// Persistent accumulators are Float64. Merges use fixed global delta order and
	// reject a nonzero delta that a Float64 accumulator cannot represent, rather
	// than silently losing long-run regret or average-strategy mass.
	// Only the coordinator receives a mutable instance; workers emit deltas.
	/** Float64 reference accumulator for admitted infoset rows. */
	class MultiwaySparseRowStorage
	{
	public:
#pragma pack(push, 8)
		struct CheckpointRowView
		{
			const MultiwaySparseRowMetadata* metadata = nullptr;
			const double* regrets = nullptr;
			const double* strategy_sums = nullptr;
			std::size_t value_count = 0U;
		};
#pragma pack(pop)

		/** Creates a row store with maximum row and value capacities. */
		MultiwaySparseRowStorage(std::size_t max_rows, std::size_t max_values);

		[[nodiscard]] bool has_row(MultiwayInfosetId infoset) const noexcept;
		[[nodiscard]] const MultiwaySparseRowMetadata* metadata(MultiwayInfosetId infoset) const noexcept;
		[[nodiscard]] std::vector<Probability> average_strategy(
			MultiwayInfosetId infoset,
			std::uint32_t bucket) const;
		void average_strategy_into(
			MultiwayInfosetId infoset,
			std::uint32_t bucket,
			Probability* output,
			std::size_t output_size) const;
		[[nodiscard]] std::vector<Probability> regret_matched_strategy(
			MultiwayInfosetId infoset,
			std::uint32_t bucket) const;
		void regret_matched_strategy_into(
			MultiwayInfosetId infoset,
			std::uint32_t bucket,
			Probability* output,
			std::size_t output_size) const;
		[[nodiscard]] bool action_below_regret(
			MultiwayInfosetId infoset, std::uint32_t bucket, std::uint8_t action,
			double threshold) const noexcept;
		[[nodiscard]] std::vector<double> strategy_sums(
			MultiwayInfosetId infoset,
			std::uint32_t bucket) const;
		void scale_regrets(double factor);
		[[nodiscard]] std::size_t scale_and_prune_regrets(
			double factor, double threshold, double regret_floor) noexcept;
		[[nodiscard]] std::size_t prune_negative_regrets(
			double threshold = 0.0, double regret_floor = 0.0) noexcept;
		/** Admits a sorted batch of row shapes using parallel new-row flags. */
		void admit_rows(
			const std::vector<MultiwaySparseRowShape>& shapes,
			const std::vector<std::uint8_t>& new_row_flags);
		[[nodiscard]] std::size_t row_count() const noexcept { return metadata_.size(); }
		[[nodiscard]] std::size_t value_count() const noexcept { return regret_.size(); }
		[[nodiscard]] std::size_t value_capacity_limit() const noexcept { return max_values_; }
		[[nodiscard]] const std::vector<MultiwaySparseRowMetadata>& rows() const noexcept { return metadata_; }
		[[nodiscard]] CheckpointRowView checkpoint_row(std::size_t index) const noexcept
		{
			if (index >= metadata_.size())
				return {};
			const auto& row = metadata_[index];
			return { &row, regret_.data() + row.regret_offset,
				strategy_sum_.data() + row.strategy_sum_offset, row.value_count() };
		}
		/** Returns categorized memory accounting for the reference backend. */
		[[nodiscard]] MultiwaySparseStorageMemorySnapshot memory_snapshot() const noexcept;

	private:
		friend class MultiwaySolverCoordinator;

		void admit_row(const MultiwaySparseRowShape& shape);
		void apply_delta(
			MultiwayInfosetId infoset,
			std::uint32_t bucket,
			std::uint8_t action,
			double regret,
			double strategy_sum);

		std::size_t max_rows_ = 0;
		std::size_t max_values_ = 0;
		std::vector<MultiwaySparseRowMetadata> metadata_;
		std::vector<double> regret_;
		std::vector<double> strategy_sum_;
	};

	/** One worker's regret and average-strategy update for an action bucket. */
#pragma pack(push, 8)
	struct MultiwayWorkerDelta
	{
		MultiwayInfosetId infoset{};
		std::uint32_t bucket = 0;
		std::uint8_t action = 0;
		double regret = 0.0;
		double strategy_sum = 0.0;
		std::uint64_t trajectory_id = 0;
	};
#pragma pack(pop)

	// Bounded worker-local stream. Traversal appends allocation-free after the
	// constructor reserves capacity, sorts once at the worker boundary, and never
	// accesses coordinator storage directly.
	/** Preallocated worker-local delta buffer, sorted before coordinator merge. */
	class MultiwayWorkerDeltaStream
	{
	public:
		/** Reserves capacity for deltas generated by worker_index. */
		MultiwayWorkerDeltaStream(std::size_t worker_index, std::size_t capacity);

		[[nodiscard]] std::size_t worker_index() const noexcept { return worker_index_; }
		[[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
		[[nodiscard]] std::size_t size() const noexcept { return deltas_.size(); }
		[[nodiscard]] bool capacity_exhausted() const noexcept { return capacity_exhausted_; }
		void mark_capacity_exhausted() noexcept { capacity_exhausted_ = true; }
		void clear_capacity_exhaustion() noexcept { capacity_exhausted_ = false; }
		/** Appends a delta without growing storage, or reports capacity exhaustion. */
		[[nodiscard]] bool try_append(const MultiwayWorkerDelta& delta) noexcept;
		void rewind(std::size_t size) noexcept;
		void sort_fixed_order() noexcept;
		[[nodiscard]] bool is_fixed_order() const noexcept;
		[[nodiscard]] const std::vector<MultiwayWorkerDelta>& deltas() const noexcept { return deltas_; }
		[[nodiscard]] MultiwayMemoryComponent memory_snapshot() const noexcept;

	private:
		std::size_t worker_index_ = 0;
		std::size_t capacity_ = 0;
		bool capacity_exhausted_ = false;
		std::vector<MultiwayWorkerDelta> deltas_;
	};

#pragma pack(push, 8)
	struct MultiwayRootActionProbability
	{
		MultiwayActionDescriptor action{};
		Probability probability = 0.0;
	};
#pragma pack(pop)

	/** Probabilities for the root infoset and bucket of one solve. */
#pragma pack(push, 8)
	struct MultiwayRootPolicy
	{
		MultiwayPublicStateId public_state{};
		MultiwayInfosetId infoset{};
		std::uint32_t bucket = 0;
		std::vector<MultiwayRootActionProbability> actions;
	};
#pragma pack(pop)

	/** Batch, traversal, admission, and optional quality results for a solve. */
#pragma pack(push, 8)
	struct MultiwaySolveDiagnostics
	{
		std::uint64_t batches_completed = 0;
		std::uint64_t trajectories_attempted = 0;
		std::uint64_t trajectories_accepted = 0;
		std::uint64_t trajectories_discarded = 0;
		std::uint64_t public_states_admitted = 0;
		std::uint64_t sparse_rows_admitted = 0;
		std::uint64_t preflop_rows_admitted = 0;
		std::uint64_t flop_rows_admitted = 0;
		std::uint64_t turn_rows_admitted = 0;
		std::uint64_t river_rows_admitted = 0;
		std::uint64_t worker_delta_entries_merged = 0;
		std::uint64_t terminal_visits = 0;
		std::uint64_t leaf_visits = 0;
		std::array<std::uint64_t, 4> street_visits{};
		std::uint64_t missing_lookup_requests = 0;
		std::uint64_t coordinator_lock_wait_nanoseconds = 0;
		std::uint64_t last_merged_stream_fingerprint = 0U;
		double traversal_seconds = 0.0;
		double merge_seconds = 0.0;
		double export_seconds = 0.0;
		std::optional<MultiwayNashConv> quality;
	};
#pragma pack(pop)

	inline constexpr std::size_t MULTIWAY_DELTA_TOURNAMENT_STREAM_THRESHOLD = 4U;

	enum class MultiwayDeltaMergePath : std::uint8_t
	{
		Automatic,
		Reference,
		Tournament
	};

	[[nodiscard]] MultiwayDeltaMergePath select_multiway_delta_merge_path(std::size_t stream_count) noexcept;

	// Cold coordinator admission diagnostics. These counters are runtime-only
	// telemetry and do not affect strategy identity or deterministic merges.
#pragma pack(push, 8)
	struct MultiwayAdmissionDiagnostics
	{
		std::uint64_t raw_public_state_candidates = 0U;
		std::uint64_t raw_row_candidates = 0U;
		std::uint64_t worker_local_unique_public_state_candidates = 0U;
		std::uint64_t worker_local_unique_row_candidates = 0U;
		std::uint64_t globally_unique_public_state_candidates = 0U;
		std::uint64_t globally_unique_row_candidates = 0U;
		std::uint64_t already_admitted_public_state_candidates = 0U;
		std::uint64_t already_admitted_row_candidates = 0U;
		std::uint64_t newly_admitted_public_state_candidates = 0U;
		std::uint64_t newly_admitted_row_candidates = 0U;
		std::uint64_t parent_resolution_passes = 0U;
		std::uint64_t parent_resolution_probes = 0U;
		std::uint64_t descriptor_reconstructions = 0U;
		std::uint64_t packed_public_state_compatibility_checks = 0U;
		std::uint64_t existing_public_state_checks = 0U;
		std::uint64_t new_public_state_validations = 0U;
		std::uint64_t parent_catalog_resolutions = 0U;
		std::uint64_t row_batch_state_resolutions = 0U;
		std::uint64_t row_catalog_state_resolutions = 0U;
		std::uint64_t lock_acquisitions = 0U;
		std::uint64_t discovery_prepare_nanoseconds = 0U;
		std::uint64_t discovery_merge_nanoseconds = 0U;
		std::uint64_t discovery_public_state_merge_nanoseconds = 0U;
		std::uint64_t discovery_row_merge_nanoseconds = 0U;
		std::uint64_t discovery_public_state_source_elements = 0U;
		std::uint64_t discovery_row_source_elements = 0U;
		std::uint64_t discovery_public_descriptor_copy_count = 0U;
		std::uint64_t discovery_public_descriptor_copy_bytes = 0U;
		std::uint64_t discovery_nested_descriptor_copy_count = 0U;
		std::uint64_t discovery_nested_descriptor_copy_bytes = 0U;
		std::uint64_t discovery_output_capacity_reuse_events = 0U;
		std::uint64_t discovery_output_capacity_reuse_bytes = 0U;
		std::uint64_t discovery_public_state_duplicate_candidates = 0U;
		std::uint64_t discovery_row_duplicate_candidates = 0U;
		std::uint64_t discovery_single_stream_batches = 0U;
		std::uint64_t discovery_one_stream_fast_path_uses = 0U;
		std::uint64_t parent_order_nanoseconds = 0U;
		std::uint64_t state_catalog_classification_nanoseconds = 0U;
		std::uint64_t public_state_validation_nanoseconds = 0U;
		std::uint64_t parent_transition_validation_nanoseconds = 0U;
		std::uint64_t state_preflight_nanoseconds = 0U;
		std::uint64_t row_state_resolution_nanoseconds = 0U;
		std::uint64_t row_shape_validation_nanoseconds = 0U;
		std::uint64_t row_preflight_nanoseconds = 0U;
		std::uint64_t catalog_commit_nanoseconds = 0U;
		std::uint64_t storage_commit_nanoseconds = 0U;
		std::uint64_t catalog_menu_lookup_nanoseconds = 0U;
		std::uint64_t catalog_menu_key_nanoseconds = 0U;
		std::uint64_t catalog_menu_index_lookup_nanoseconds = 0U;
		std::uint64_t catalog_menu_equality_nanoseconds = 0U;
		std::uint64_t catalog_node_pack_nanoseconds = 0U;
		std::uint64_t catalog_reserve_nanoseconds = 0U;
		std::uint64_t catalog_append_nanoseconds = 0U;
		std::uint64_t catalog_index_merge_nanoseconds = 0U;
		std::uint64_t catalog_index_insertion_nanoseconds = 0U;
		std::uint64_t catalog_menu_index_probes = 0U;
		std::uint64_t catalog_menu_equality_checks = 0U;
		std::uint64_t catalog_existing_menu_hits = 0U;
		std::uint64_t catalog_batch_menu_reuse_hits = 0U;
		std::uint64_t catalog_new_menus = 0U;
		std::uint64_t catalog_menu_id_collision_misses = 0U;
		std::uint64_t catalog_output_capacity_reuse_events = 0U;
		std::uint64_t catalog_output_capacity_reuse_bytes = 0U;
		std::uint64_t catalog_public_descriptor_copy_count = 0U;
		std::uint64_t catalog_public_descriptor_copy_bytes = 0U;
		std::uint64_t catalog_nested_descriptor_copy_count = 0U;
		std::uint64_t catalog_nested_descriptor_copy_bytes = 0U;
		std::uint64_t public_state_betting_board_validation_nanoseconds = 0U;
		std::uint64_t public_state_menu_validation_nanoseconds = 0U;
		std::uint64_t public_state_history_identity_validation_nanoseconds = 0U;
		std::uint64_t row_admission_nanoseconds = 0U;
		std::uint64_t parent_transition_fixed_state_nanoseconds = 0U;
		std::uint64_t parent_transition_action_edge_nanoseconds = 0U;
		std::uint64_t parent_transition_board_chance_edge_nanoseconds = 0U;
		std::uint64_t parent_transition_street_edge_nanoseconds = 0U;
		std::uint64_t parent_transition_action_edges = 0U;
		std::uint64_t parent_transition_board_chance_edges = 0U;
		std::uint64_t parent_transition_street_edges = 0U;
		std::uint64_t parent_transition_action_history_prefix_elements = 0U;
		std::uint64_t parent_transition_action_menu_probes = 0U;
		std::vector<std::uint64_t> worker_raw_public_state_candidates_by_worker;
		std::vector<std::uint64_t> worker_raw_row_candidates_by_worker;
		std::vector<std::uint64_t> worker_local_unique_public_state_candidates_by_worker;
		std::vector<std::uint64_t> worker_local_unique_row_candidates_by_worker;

		void accumulate(const MultiwayAdmissionDiagnostics& other)
		{
			raw_public_state_candidates += other.raw_public_state_candidates;
			raw_row_candidates += other.raw_row_candidates;
			worker_local_unique_public_state_candidates += other.worker_local_unique_public_state_candidates;
			worker_local_unique_row_candidates += other.worker_local_unique_row_candidates;
			globally_unique_public_state_candidates += other.globally_unique_public_state_candidates;
			globally_unique_row_candidates += other.globally_unique_row_candidates;
			already_admitted_public_state_candidates += other.already_admitted_public_state_candidates;
			already_admitted_row_candidates += other.already_admitted_row_candidates;
			newly_admitted_public_state_candidates += other.newly_admitted_public_state_candidates;
			newly_admitted_row_candidates += other.newly_admitted_row_candidates;
			parent_resolution_passes += other.parent_resolution_passes;
			parent_resolution_probes += other.parent_resolution_probes;
			descriptor_reconstructions += other.descriptor_reconstructions;
			packed_public_state_compatibility_checks += other.packed_public_state_compatibility_checks;
			existing_public_state_checks += other.existing_public_state_checks;
			new_public_state_validations += other.new_public_state_validations;
			parent_catalog_resolutions += other.parent_catalog_resolutions;
			row_batch_state_resolutions += other.row_batch_state_resolutions;
			row_catalog_state_resolutions += other.row_catalog_state_resolutions;
			lock_acquisitions += other.lock_acquisitions;
			discovery_prepare_nanoseconds += other.discovery_prepare_nanoseconds;
			discovery_merge_nanoseconds += other.discovery_merge_nanoseconds;
			discovery_public_state_merge_nanoseconds += other.discovery_public_state_merge_nanoseconds;
			discovery_row_merge_nanoseconds += other.discovery_row_merge_nanoseconds;
			discovery_public_state_source_elements += other.discovery_public_state_source_elements;
			discovery_row_source_elements += other.discovery_row_source_elements;
			discovery_public_descriptor_copy_count += other.discovery_public_descriptor_copy_count;
			discovery_public_descriptor_copy_bytes += other.discovery_public_descriptor_copy_bytes;
			discovery_nested_descriptor_copy_count += other.discovery_nested_descriptor_copy_count;
			discovery_nested_descriptor_copy_bytes += other.discovery_nested_descriptor_copy_bytes;
			discovery_output_capacity_reuse_events += other.discovery_output_capacity_reuse_events;
			discovery_output_capacity_reuse_bytes += other.discovery_output_capacity_reuse_bytes;
			discovery_public_state_duplicate_candidates += other.discovery_public_state_duplicate_candidates;
			discovery_row_duplicate_candidates += other.discovery_row_duplicate_candidates;
			discovery_single_stream_batches += other.discovery_single_stream_batches;
			discovery_one_stream_fast_path_uses += other.discovery_one_stream_fast_path_uses;
			parent_order_nanoseconds += other.parent_order_nanoseconds;
			state_catalog_classification_nanoseconds += other.state_catalog_classification_nanoseconds;
			public_state_validation_nanoseconds += other.public_state_validation_nanoseconds;
			parent_transition_validation_nanoseconds += other.parent_transition_validation_nanoseconds;
			state_preflight_nanoseconds += other.state_preflight_nanoseconds;
			row_state_resolution_nanoseconds += other.row_state_resolution_nanoseconds;
			row_shape_validation_nanoseconds += other.row_shape_validation_nanoseconds;
			row_preflight_nanoseconds += other.row_preflight_nanoseconds;
			catalog_commit_nanoseconds += other.catalog_commit_nanoseconds;
			storage_commit_nanoseconds += other.storage_commit_nanoseconds;
			catalog_menu_lookup_nanoseconds += other.catalog_menu_lookup_nanoseconds;
			catalog_menu_key_nanoseconds += other.catalog_menu_key_nanoseconds;
			catalog_menu_index_lookup_nanoseconds += other.catalog_menu_index_lookup_nanoseconds;
			catalog_menu_equality_nanoseconds += other.catalog_menu_equality_nanoseconds;
			catalog_node_pack_nanoseconds += other.catalog_node_pack_nanoseconds;
			catalog_reserve_nanoseconds += other.catalog_reserve_nanoseconds;
			catalog_append_nanoseconds += other.catalog_append_nanoseconds;
			catalog_index_merge_nanoseconds += other.catalog_index_merge_nanoseconds;
			catalog_index_insertion_nanoseconds += other.catalog_index_insertion_nanoseconds;
			catalog_menu_index_probes += other.catalog_menu_index_probes;
			catalog_menu_equality_checks += other.catalog_menu_equality_checks;
			catalog_existing_menu_hits += other.catalog_existing_menu_hits;
			catalog_batch_menu_reuse_hits += other.catalog_batch_menu_reuse_hits;
			catalog_new_menus += other.catalog_new_menus;
			catalog_menu_id_collision_misses += other.catalog_menu_id_collision_misses;
			catalog_output_capacity_reuse_events += other.catalog_output_capacity_reuse_events;
			catalog_output_capacity_reuse_bytes += other.catalog_output_capacity_reuse_bytes;
			catalog_public_descriptor_copy_count += other.catalog_public_descriptor_copy_count;
			catalog_public_descriptor_copy_bytes += other.catalog_public_descriptor_copy_bytes;
			catalog_nested_descriptor_copy_count += other.catalog_nested_descriptor_copy_count;
			catalog_nested_descriptor_copy_bytes += other.catalog_nested_descriptor_copy_bytes;
			public_state_betting_board_validation_nanoseconds += other.public_state_betting_board_validation_nanoseconds;
			public_state_menu_validation_nanoseconds += other.public_state_menu_validation_nanoseconds;
			public_state_history_identity_validation_nanoseconds += other.public_state_history_identity_validation_nanoseconds;
			row_admission_nanoseconds += other.row_admission_nanoseconds;
			parent_transition_fixed_state_nanoseconds += other.parent_transition_fixed_state_nanoseconds;
			parent_transition_action_edge_nanoseconds += other.parent_transition_action_edge_nanoseconds;
			parent_transition_board_chance_edge_nanoseconds += other.parent_transition_board_chance_edge_nanoseconds;
			parent_transition_street_edge_nanoseconds += other.parent_transition_street_edge_nanoseconds;
			parent_transition_action_edges += other.parent_transition_action_edges;
			parent_transition_board_chance_edges += other.parent_transition_board_chance_edges;
			parent_transition_street_edges += other.parent_transition_street_edges;
			parent_transition_action_history_prefix_elements += other.parent_transition_action_history_prefix_elements;
			parent_transition_action_menu_probes += other.parent_transition_action_menu_probes;
			const auto append = [](std::vector<std::uint64_t>& target, const std::vector<std::uint64_t>& source) {
				if (target.size() < source.size())
					target.resize(source.size(), 0U);
				for (std::size_t index = 0U; index < source.size(); ++index)
					target[index] += source[index];
			};
			append(worker_raw_public_state_candidates_by_worker, other.worker_raw_public_state_candidates_by_worker);
			append(worker_raw_row_candidates_by_worker, other.worker_raw_row_candidates_by_worker);
			append(worker_local_unique_public_state_candidates_by_worker, other.worker_local_unique_public_state_candidates_by_worker);
			append(worker_local_unique_row_candidates_by_worker, other.worker_local_unique_row_candidates_by_worker);
		}
	};
#pragma pack(pop)

	// Immutable boundary output. It deliberately retains only a root policy,
	// per-seat root values, and diagnostics; it never exports dense global policy.
	/** Immutable root policy, per-seat values, and diagnostics returned by solve. */
	class MultiwaySolveResult
	{
	public:
		/** Owns the completed policy, value vector, and diagnostic snapshot. */
		MultiwaySolveResult(
			MultiwayRootPolicy root_policy,
			std::vector<Value> root_values,
			MultiwaySolveDiagnostics diagnostics);

		[[nodiscard]] const MultiwayRootPolicy& root_policy() const noexcept { return root_policy_; }
		[[nodiscard]] const std::vector<Value>& root_values() const noexcept { return root_values_; }
		[[nodiscard]] const MultiwaySolveDiagnostics& diagnostics() const noexcept { return diagnostics_; }

	private:
		MultiwayRootPolicy root_policy_;
		std::vector<Value> root_values_;
		MultiwaySolveDiagnostics diagnostics_;
	};

	// Coordinator boundary for multiway batches. It is the sole owner of public
	// state admission and row mutation. This is intentionally not a traversal API.
	/** Sole owner of public-state admission and mutable solver accumulators. */
	class MultiwaySolverCoordinator
	{
	public:
		class ExportLease;
		/** Creates coordinator-owned catalogs and storage for a validated request. */
		explicit MultiwaySolverCoordinator(const MultiwaySolveRequest& request);
		~MultiwaySolverCoordinator();

		/** Validates and admits one public state outside traversal kernels. */
		void admit_public_state(const MultiwayPublicStateDescriptor& state);
		// Inputs must be canonical and public_states must be sorted by id. The
		// parent_order indexes that stream in parent-first order.
		/** Admits prevalidated public states and row shapes in parent-first order. */
		void admit_prepared_batch(
			const std::vector<MultiwayPublicStateDescriptor>& public_states,
			const std::vector<std::size_t>& parent_order,
			const std::vector<MultiwaySparseRowShape>& rows,
			const std::vector<std::size_t>* parent_indexes = nullptr);
		[[nodiscard]] static bool public_state_candidates_compatible(
			const MultiwayPublicStateDescriptor& left,
			const MultiwayPublicStateDescriptor& right) noexcept;
		/** Admits the row shape for one information set. */
		void admit_infoset_row(const MultiwaySparseRowShape& shape);
		[[nodiscard]] bool has_infoset_row(MultiwayInfosetId infoset) const;
		// Reference-backend checks are lock-free during a sealed epoch. External
		// row checks resolve one bounded index record per decision node.
		[[nodiscard]] bool has_infoset_row_epoch(MultiwayInfosetId infoset) const;
		// Resolves external metadata once; external_row is false for in-memory stores.
		[[nodiscard]] bool resolve_infoset_row_epoch(
			MultiwayInfosetId infoset,
			MultiwayExternalRowBinding& row,
			bool& external_row) const;
		[[nodiscard]] bool has_public_state_epoch(MultiwayPublicStateId id) const;
		void regret_matched_strategy_into(
			MultiwayInfosetId infoset,
			std::uint32_t bucket,
			Probability* output,
			std::size_t output_size) const;
		/** Merges bounded worker deltas using the configured deterministic order. */
		void merge_worker_streams(const std::vector<MultiwayWorkerDeltaStream>& streams);
		void merge_worker_streams(const std::vector<const MultiwayWorkerDeltaStream*>& streams);
		void merge_worker_streams(
			const std::vector<MultiwayWorkerDeltaStream>& streams,
			MultiwayDeltaMergePath path);
		void merge_worker_streams(
			const std::vector<const MultiwayWorkerDeltaStream*>& streams,
			MultiwayDeltaMergePath path);

		/** Exports the accumulated average strategy for the root infoset. */
		[[nodiscard]] MultiwayRootPolicy export_root_policy() const;
		[[nodiscard]] MultiwayRootPolicy export_root_current_policy() const;
		[[nodiscard]] std::vector<double> export_root_strategy_sums() const;
		[[nodiscard]] MultiwayRootPolicy export_root_policy_since(
			const std::vector<double>& baseline_strategy_sums) const;
		void scale_regrets(double factor);
		[[nodiscard]] std::size_t scale_and_prune_regrets(
			double factor, double threshold, double regret_floor);
		void record_terminal_visit() noexcept;
		void record_leaf_visit() noexcept;
		void record_missing_lookup() noexcept;
		void merge_traversal_counters(
			std::uint64_t terminal_visits,
			std::uint64_t leaf_visits,
			std::uint64_t missing_lookup_requests) noexcept;
		[[nodiscard]] MultiwayExternalCompactPages::ReadEpoch begin_external_read_epoch() const;
		[[nodiscard]] MultiwayExternalCompactStorage::PinnedBucket pin_external_read_bucket_epoch(
			const MultiwayExternalRowBinding& row, std::uint32_t bucket,
			const MultiwayExternalCompactPages::ReadEpoch& epoch,
			std::int32_t* regret_scratch, std::uint64_t* mass_scratch) const;
		void regret_matched_strategy_into_epoch(
			const MultiwayExternalCompactStorage::PinnedBucket& bucket,
			Probability* output, std::size_t output_size) const;
		void actions_below_regret_epoch(
			const MultiwayExternalCompactStorage::PinnedBucket& bucket,
			double threshold, bool* output, std::size_t output_size) const;
		void unpin_external_read_bucket_epoch(
			MultiwayExternalCompactStorage::PinnedBucket& bucket) const noexcept;
		void regret_matched_strategy_into_epoch(
			MultiwayInfosetId infoset,
			std::uint32_t bucket,
			Probability* output,
			std::size_t output_size) const;
		void regret_matched_strategy_into_epoch(
			const MultiwayExternalRowBinding& row,
			std::uint32_t bucket,
			Probability* output,
			std::size_t output_size) const;
		[[nodiscard]] bool action_below_regret_epoch(
			MultiwayInfosetId infoset, std::uint32_t bucket, std::uint8_t action,
			double threshold) const;
		void actions_below_regret_epoch(
			MultiwayInfosetId infoset, std::uint32_t bucket, double threshold,
			bool* output, std::size_t output_size) const;
		void actions_below_regret_epoch(
			const MultiwayExternalRowBinding& row, std::uint32_t bucket,
			double threshold, bool* output, std::size_t output_size) const;
		void actions_below_regret(
			MultiwayInfosetId infoset, std::uint32_t bucket, double threshold,
			bool* output, std::size_t output_size) const;
		[[nodiscard]] bool action_below_regret(
			MultiwayInfosetId infoset, std::uint32_t bucket, std::uint8_t action,
			double threshold) const;
		[[nodiscard]] std::size_t prune_negative_regrets(
			double threshold = 0.0, double regret_floor = 0.0);
		[[nodiscard]] const MultiwaySparseRowStorage& storage() const noexcept { return storage_; }
		[[nodiscard]] const MultiwayCompactStorage* compact_storage() const noexcept { return compact_storage_.get(); }
		[[nodiscard]] const MultiwayPublicCatalog& public_catalog() const noexcept { return public_catalog_; }
		[[nodiscard]] const MultiwaySolveDiagnostics& diagnostics() const noexcept { return diagnostics_; }
		[[nodiscard]] MultiwayCoordinatorMemorySnapshot memory_snapshot() const noexcept;
		[[nodiscard]] const MultiwaySolverLimits& limits() const noexcept { return request_.limits(); }
		void set_admission_diagnostics(MultiwayAdmissionDiagnostics* diagnostics) noexcept
		{
			admission_diagnostics_ = diagnostics;
		}
		[[nodiscard]] std::size_t merge_scratch_capacity() const noexcept
		{
			return static_cast<std::size_t>(request_.limits().worker_count) * request_.limits().regret_delta_capacity();
		}
		[[nodiscard]] static std::size_t pending_merge_cell_size() noexcept;
		[[nodiscard]] std::size_t merge_tournament_scratch_capacity() const noexcept
		{
			return merge_tournament_.capacity();
		}
		[[nodiscard]] const MultiwayRootSnapshot& root() const noexcept { return request_.root(); }
		[[nodiscard]] bool has_public_state(MultiwayPublicStateId id) const;
		[[nodiscard]] const MultiwayPublicStateDescriptor* find_public_state(
			MultiwayPublicStateId id) const noexcept;
		/** Copies coordinator state into a resumable checkpoint snapshot. */
		[[nodiscard]] MultiwayCoordinatorCheckpoint checkpoint() const;
		/** Restores coordinator state from a validated compatible checkpoint. */
		void restore_checkpoint(const MultiwayCoordinatorCheckpoint& checkpoint);
		/** Acquires a shared immutable-epoch lease for policy export. */
		ExportLease acquire_export_lease() const;
		/** Acquires an exclusive snapshot lease for checkpoint access. */
		ExportLease acquire_checkpoint_lease() const;
		void set_external_publication_observer(MultiwayExternalPublicationObserver observer, void* context);

	private:
		friend class MultiwayTerminalAdapter;
#pragma pack(push, 8)
		struct PendingMergeCell
		{
			std::size_t index = 0U;
			double regret = 0.0;
			double strategy_sum = 0.0;
		};
#pragma pack(pop)
#pragma pack(push, 8)
		struct PreparedAdmissionSummary
		{
			std::size_t new_state_count = 0U;
			std::size_t new_row_count = 0U;
			std::size_t new_value_count = 0U;
			std::size_t current_row_count = 0U;
			std::size_t current_value_count = 0U;
			bool compact = false;
			bool external = false;
		};
#pragma pack(pop)

		[[nodiscard]] const MultiwayPublicStateDescriptor* public_state(
			MultiwayPublicStateId id) const;
		void validate_prepared_batch_inputs(
			const std::vector<MultiwayPublicStateDescriptor>& public_states,
			const std::vector<std::size_t>& parent_order,
			const std::vector<MultiwaySparseRowShape>& rows,
			const std::vector<std::size_t>* parent_indexes) const;
		[[nodiscard]] std::size_t preflight_prepared_states(
			const std::vector<MultiwayPublicStateDescriptor>& public_states,
			const std::vector<std::size_t>& parent_order,
			const std::vector<MultiwaySparseRowShape>& rows,
			const std::vector<std::size_t>* parent_indexes);
		[[nodiscard]] PreparedAdmissionSummary preflight_prepared_rows(
			const std::vector<MultiwayPublicStateDescriptor>& public_states,
			const std::vector<MultiwaySparseRowShape>& rows,
			std::size_t new_state_count);
		void commit_prepared_batch(
			const std::vector<MultiwayPublicStateDescriptor>& public_states,
			const std::vector<MultiwaySparseRowShape>& rows,
			const PreparedAdmissionSummary& summary);
		[[nodiscard]] std::uint64_t merge_worker_stream_cells(
			const std::vector<const MultiwayWorkerDeltaStream*>& streams,
			MultiwayDeltaMergePath path, std::size_t delta_count);
		void merge_worker_streams_locked(
			const std::vector<const MultiwayWorkerDeltaStream*>& streams,
			MultiwayDeltaMergePath path);
		void actions_below_regret_locked(
			MultiwayInfosetId infoset, std::uint32_t bucket, double threshold,
			bool* output, std::size_t output_size) const;

		MultiwaySolveRequest request_;
		MultiwaySparseRowStorage storage_;
		std::unique_ptr<MultiwayCompactStorage> compact_storage_;
		std::unique_ptr<MultiwayExternalTrainingStorage> external_storage_;
		MultiwayPublicCatalog public_catalog_;
		std::vector<const MultiwayWorkerDeltaStream*> merge_stream_views_;
		std::vector<std::size_t> merge_stream_cursors_;
		std::vector<std::size_t> merge_tournament_;
		std::vector<PendingMergeCell> pending_merge_cells_;
		std::vector<std::uint8_t> admission_processed_states_;
		std::vector<std::uint8_t> admission_new_states_;
		std::vector<const MultiwayPackedPublicNode*> admission_existing_nodes_;
		std::vector<games::multiway::MultiwayFixedState> admission_state_fixed_states_;
		std::vector<std::uint8_t> admission_new_rows_;
		std::vector<std::uint8_t> admission_new_row_streets_;
		std::vector<std::size_t> admission_row_state_indexes_;
		MultiwayExternalRowLookupScratch admission_external_row_lookup_scratch_;
		std::vector<MultiwayExternalRowMetadata> admission_external_existing_rows_;
		std::vector<MultiwaySparseRowShape> admission_external_new_rows_;
		std::vector<std::uint64_t> admission_state_menu_keys_;
		std::vector<std::uint8_t> admission_state_action_counts_;
		std::vector<std::uint8_t> admission_state_streets_;
		std::vector<core::PlayerId> admission_state_current_players_;
		std::vector<std::uint8_t> admission_state_next_node_kinds_;
		std::vector<std::uint32_t> admission_state_menu_handles_;
		MultiwaySolveDiagnostics diagnostics_;
		MultiwayAdmissionDiagnostics* admission_diagnostics_ = nullptr;
		mutable std::shared_mutex traversal_mutex_;
	};

	class MultiwaySolverCoordinator::ExportLease
	{
	public:
		ExportLease(ExportLease&&) noexcept = default;
		ExportLease& operator=(ExportLease&&) noexcept = default;
		ExportLease(const ExportLease&) = delete;
		ExportLease& operator=(const ExportLease&) = delete;

		[[nodiscard]] const MultiwaySparseRowStorage& storage() const noexcept { return coordinator_->storage_; }
		[[nodiscard]] const MultiwayCompactStorage* compact_storage() const noexcept { return coordinator_->compact_storage_.get(); }
		[[nodiscard]] const MultiwayExternalTrainingStorage* external_storage() const noexcept { return coordinator_->external_storage_.get(); }
		[[nodiscard]] const MultiwayPublicCatalog& public_catalog() const noexcept { return coordinator_->public_catalog_; }
		[[nodiscard]] const MultiwaySolveDiagnostics& diagnostics() const noexcept { return coordinator_->diagnostics_; }

	private:
		friend class MultiwaySolverCoordinator;
		explicit ExportLease(const MultiwaySolverCoordinator& coordinator)
			: coordinator_(&coordinator), lock_(coordinator.traversal_mutex_)
		{
		}

		const MultiwaySolverCoordinator* coordinator_ = nullptr;
		std::unique_lock<std::shared_mutex> lock_;
	};

} // namespace texas::solver::multiway
