#include "solver/multiway/abstraction/multiway_public_builder.hpp"
#include "core/fingerprint.hpp"
#include "games/multiway_fixed.hpp"
#include "util/tracy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace texas::solver::multiway
{
	namespace
	{

		constexpr std::uint64_t kPublicFingerprintSchemaVersion = 2U;

		enum class FingerprintField : std::uint8_t
		{
			Schema = 1U,
			ActionMenu = 2U,
			History = 3U,
			BettingStacks = 4U,
			BettingContributions = 5U,
			BettingStreetContributions = 6U,
			BettingFolded = 7U,
			BettingAllIn = 8U,
			BettingMayRaise = 9U,
			BettingPending = 10U,
			BettingHasActed = 11U,
			BettingFaced = 12U,
			CurrentPlayer = 13U,
			LastAggressor = 14U,
			CurrentBet = 15U,
			LastFullRaise = 16U,
			BigBlind = 17U,
			Street = 18U,
			Board = 19U,
			Action = 20U,
			ActionTarget = 21U,
			ActionMenuId = 22U,
			HistoryActor = 23U,
		};

		void append_byte(std::uint64_t& hash, std::uint8_t byte) noexcept
		{
			hash ^= byte;
			hash *= texas::core::fingerprint::FNV1A_PRIME;
		}

		void append_u64_bytes(std::uint64_t& hash, std::uint64_t value) noexcept
		{
			texas::core::fingerprint::append_u64(hash, value);
		}

		void append_field_prefix(std::uint64_t& hash, FingerprintField field, std::size_t bytes) noexcept
		{
			append_byte(hash, static_cast<std::uint8_t>(field));
			append_u64_bytes(hash, static_cast<std::uint64_t>(bytes));
		}

		void append_u64_field(std::uint64_t& hash, FingerprintField field, std::uint64_t value) noexcept
		{
			append_field_prefix(hash, field, sizeof(value));
			append_u64_bytes(hash, value);
		}

		void append_i64_field(std::uint64_t& hash, FingerprintField field, std::int64_t value) noexcept
		{
			append_u64_field(hash, field, static_cast<std::uint64_t>(value));
		}

		void append_cards_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::uint8_t* cards,
			std::size_t card_count) noexcept
		{
			append_field_prefix(hash, field, card_count);
			for (std::size_t index = 0U; index < card_count; ++index)
				append_byte(hash, cards[index]);
		}

		void append_cards_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::vector<std::uint8_t>& cards) noexcept
		{
			append_cards_field(hash, field, cards.data(), cards.size());
		}

		void append_ints_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::vector<int>& values) noexcept
		{
			append_field_prefix(hash, field, values.size() * sizeof(std::uint64_t));
			for (const auto value : values)
				append_u64_bytes(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(value)));
		}

		void append_bools_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::vector<bool>& values) noexcept
		{
			append_field_prefix(hash, field, values.size());
			for (const auto value : values)
				append_byte(hash, value ? 1U : 0U);
		}

		void append_fixed_ints_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::array<int, kMultiwayFixedMaxSeats>& values,
			std::size_t value_count) noexcept
		{
			append_field_prefix(hash, field, value_count * sizeof(std::uint64_t));
			for (std::size_t index = 0U; index < value_count; ++index)
				append_u64_bytes(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(values[index])));
		}

		void append_fixed_bools_field(
			std::uint64_t& hash,
			FingerprintField field,
			const std::array<bool, kMultiwayFixedMaxSeats>& values,
			std::size_t value_count) noexcept
		{
			append_field_prefix(hash, field, value_count);
			for (std::size_t index = 0U; index < value_count; ++index)
				append_byte(hash, values[index] ? 1U : 0U);
		}

		void append_fixed_betting_fields(
			std::uint64_t& hash,
			const MultiwayFixedState& betting) noexcept
		{
			const auto seat_count = static_cast<std::size_t>(betting.seat_count);
			append_fixed_ints_field(hash, FingerprintField::BettingStacks, betting.stacks, seat_count);
			append_fixed_ints_field(hash, FingerprintField::BettingContributions, betting.contributions, seat_count);
			append_fixed_ints_field(hash, FingerprintField::BettingStreetContributions, betting.street_contributions, seat_count);
			append_fixed_bools_field(hash, FingerprintField::BettingFolded, betting.folded, seat_count);
			append_fixed_bools_field(hash, FingerprintField::BettingAllIn, betting.all_in, seat_count);
			append_fixed_bools_field(hash, FingerprintField::BettingMayRaise, betting.may_raise, seat_count);
			append_fixed_bools_field(hash, FingerprintField::BettingPending, betting.pending, seat_count);
			append_fixed_bools_field(hash, FingerprintField::BettingHasActed, betting.has_acted, seat_count);
			append_fixed_ints_field(hash, FingerprintField::BettingFaced, betting.bet_faced_when_acted, seat_count);
			append_i64_field(hash, FingerprintField::CurrentPlayer, betting.current_player);
			append_i64_field(hash, FingerprintField::LastAggressor, betting.last_aggressor);
			append_i64_field(hash, FingerprintField::CurrentBet, betting.current_bet);
			append_i64_field(hash, FingerprintField::LastFullRaise, betting.last_full_raise_size);
			append_i64_field(hash, FingerprintField::BigBlind, betting.big_blind);
			append_u64_field(hash, FingerprintField::Street, static_cast<std::uint64_t>(betting.street));
		}

		std::uint64_t non_zero(std::uint64_t value) noexcept
		{
			return value == 0U ? 1U : value;
		}

		void begin_fingerprint(std::uint64_t& hash) noexcept
		{
			hash = texas::core::fingerprint::FNV1A_OFFSET;
			append_u64_field(hash, FingerprintField::Schema, kPublicFingerprintSchemaVersion);
		}

		bool action_less(const MultiwayActionDescriptor& left, const MultiwayActionDescriptor& right) noexcept
		{
			if (left.action != right.action)
			{
				return static_cast<std::uint8_t>(left.action) < static_cast<std::uint8_t>(right.action);
			}
			return left.target_street_contribution < right.target_street_contribution;
		}

		bool same_action_target(const MultiwayActionDescriptor& left, const MultiwayActionDescriptor& right) noexcept
		{
			return left.action == right.action && left.target_street_contribution == right.target_street_contribution;
		}

		void canonicalize_board(std::vector<std::uint8_t>& board)
		{
			std::sort(board.begin(), board.end());
			if (board.size() > 5U || !are_valid_and_distinct_cards(board.data(), board.size()))
			{
				throw std::invalid_argument("multiway public builder has an invalid board");
			}
		}

		std::size_t added_board_cards(
			const std::vector<std::uint8_t>& parent,
			const std::vector<std::uint8_t>& child,
			std::array<std::uint8_t, 5U>& added)
		{
			std::size_t count = 0U;
			for (const auto card : child)
			{
				if (!std::binary_search(parent.begin(), parent.end(), card))
					added[count++] = card;
			}
			if (child.size() != parent.size() + count)
			{
				throw std::invalid_argument("multiway public builder child board does not contain its parent board");
			}
			return count;
		}

		void canonicalize_history(std::vector<MultiwayPublicHistoryEntry>& history) noexcept
		{
			for (auto& entry : history)
				entry.action.action_index = 0U;
		}

		void canonicalize_board_chance_edge(
			MultiwayPublicParentEdge& edge,
			const std::vector<std::uint8_t>& parent_board,
			const std::vector<std::uint8_t>& child_board)
		{
			std::array<std::uint8_t, 5U> added = {};
			const auto count = added_board_cards(parent_board, child_board, added);
			if (count == 0U)
			{
				throw std::invalid_argument("multiway public builder chance child must add board cards");
			}
			edge.dealt_cards.assign(added.begin(), added.begin() + static_cast<std::ptrdiff_t>(count));
			edge.dealt_card = added[0];
		}

		MultiwayBoardRunoutState runout_state(const MultiwayState& state, std::size_t board_count)
		{
			if (board_count > 5U)
				throw std::invalid_argument("multiway public builder has an oversized board");
			return {
				static_cast<std::uint8_t>(5U - board_count),
				state.requires_board_runout(),
			};
		}

		void append_action_menu(
			std::uint64_t& hash,
			const MultiwayActionDescriptor* menu,
			std::size_t action_count) noexcept
		{
			append_field_prefix(hash, FingerprintField::ActionMenu, action_count * 2U * sizeof(std::uint64_t));
			for (std::size_t index = 0U; index < action_count; ++index)
			{
				const auto& action = menu[index];
				append_u64_bytes(hash, static_cast<std::uint64_t>(action.action));
				append_u64_bytes(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(action.target_street_contribution)));
			}
		}

		void append_action_menu(
			std::uint64_t& hash,
			const std::vector<MultiwayActionDescriptor>& menu) noexcept
		{
			append_action_menu(hash, menu.data(), menu.size());
		}

		void append_history(
			std::uint64_t& hash,
			const MultiwayPublicHistoryEntry* history,
			std::size_t history_count) noexcept
		{
			append_field_prefix(hash, FingerprintField::History, history_count * 4U * sizeof(std::uint64_t));
			for (std::size_t index = 0U; index < history_count; ++index)
			{
				const auto& entry = history[index];
				append_u64_bytes(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.actor)));
				append_u64_bytes(hash, static_cast<std::uint64_t>(entry.action.action));
				append_u64_bytes(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.action.target_street_contribution)));
				append_u64_bytes(hash, entry.action.action_menu_id);
			}
		}

		void append_history(
			std::uint64_t& hash,
			const std::vector<MultiwayPublicHistoryEntry>& history) noexcept
		{
			append_history(hash, history.data(), history.size());
		}

		void append_history_pair(
			std::uint64_t& first_hash,
			std::uint64_t& second_hash,
			const MultiwayPublicHistoryEntry* history,
			std::size_t history_count) noexcept
		{
			const auto history_bytes = history_count * 4U * sizeof(std::uint64_t);
			append_field_prefix(first_hash, FingerprintField::History, history_bytes);
			append_field_prefix(second_hash, FingerprintField::History, history_bytes);
			for (std::size_t index = 0U; index < history_count; ++index)
			{
				const auto& entry = history[index];
				const std::array<std::uint64_t, 4U> fields = {
					static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.actor)),
					static_cast<std::uint64_t>(entry.action.action),
					static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.action.target_street_contribution)),
					entry.action.action_menu_id,
				};
				for (const auto field : fields)
				{
					append_u64_bytes(first_hash, field);
					append_u64_bytes(second_hash, field);
				}
			}
		}

		bool valid_history_action(MultiwayAction action) noexcept
		{
			return action == MultiwayAction::Fold || action == MultiwayAction::Check || action == MultiwayAction::Call || action == MultiwayAction::Bet || action == MultiwayAction::Raise || action == MultiwayAction::AllIn;
		}

		bool valid_schema_v2_history(
			const MultiwayPublicHistoryEntry* history,
			std::size_t history_count,
			std::size_t seat_count) noexcept
		{
			for (std::size_t index = 0U; index < history_count; ++index)
			{
				const auto& entry = history[index];
				if (entry.actor < 0 || static_cast<std::size_t>(entry.actor) >= seat_count || !valid_history_action(entry.action.action) || entry.action.action_index != 0U || entry.action.action_menu_id == 0U || entry.action.target_street_contribution < 0)
					return false;
			}
			return true;
		}

		bool valid_schema_v2_history(
			const std::vector<MultiwayPublicHistoryEntry>& history,
			std::size_t seat_count) noexcept
		{
			return valid_schema_v2_history(history.data(), history.size(), seat_count);
		}

		bool inspect_schema_v2_identity_raw(
			const MultiwayBettingSnapshot& betting,
			const std::uint8_t* board,
			std::size_t board_count,
			const MultiwayPublicHistoryEntry* history,
			std::size_t history_count,
			const MultiwayActionDescriptor* legal_actions,
			std::size_t legal_action_count,
			MultiwayPublicIdentityInspection& output) noexcept
		{
			output = {};
			if ((board_count != 0U && board == nullptr) ||
				(history_count != 0U && history == nullptr) ||
				(legal_action_count != 0U && legal_actions == nullptr) ||
				board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
				history_count > std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
				history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
				legal_action_count > std::numeric_limits<std::size_t>::max() / (2U * sizeof(std::uint64_t)) ||
				legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayActionDescriptor) ||
				!valid_schema_v2_history(history, history_count, betting.stacks.size()))
				return false;

			std::uint64_t history_hash = 0U;
			std::uint64_t public_state_hash = 0U;
			begin_fingerprint(history_hash);
			begin_fingerprint(public_state_hash);
			append_ints_field(public_state_hash, FingerprintField::BettingStacks, betting.stacks);
			append_ints_field(public_state_hash, FingerprintField::BettingContributions, betting.contributions);
			append_ints_field(public_state_hash, FingerprintField::BettingStreetContributions, betting.street_contributions);
			append_bools_field(public_state_hash, FingerprintField::BettingFolded, betting.folded);
			append_bools_field(public_state_hash, FingerprintField::BettingAllIn, betting.all_in);
			append_bools_field(public_state_hash, FingerprintField::BettingMayRaise, betting.may_raise);
			append_bools_field(public_state_hash, FingerprintField::BettingPending, betting.pending);
			append_bools_field(public_state_hash, FingerprintField::BettingHasActed, betting.has_acted);
			append_ints_field(public_state_hash, FingerprintField::BettingFaced, betting.bet_faced_when_acted);
			append_i64_field(public_state_hash, FingerprintField::CurrentPlayer, betting.current_player);
			append_i64_field(public_state_hash, FingerprintField::LastAggressor, betting.last_aggressor);
			append_i64_field(public_state_hash, FingerprintField::CurrentBet, betting.current_bet);
			append_i64_field(public_state_hash, FingerprintField::LastFullRaise, betting.last_full_raise_size);
			append_i64_field(public_state_hash, FingerprintField::BigBlind, betting.big_blind);
			append_u64_field(public_state_hash, FingerprintField::Street, static_cast<std::uint64_t>(betting.street));
			append_cards_field(public_state_hash, FingerprintField::Board, board, board_count);
			append_history_pair(history_hash, public_state_hash, history, history_count);
			append_action_menu(public_state_hash, legal_actions, legal_action_count);
			output = { non_zero(history_hash), { non_zero(public_state_hash) }, true };
			return true;
		}

		bool inspect_schema_v2_identity_raw(
			const MultiwayFixedState& betting,
			const std::uint8_t* board,
			std::size_t board_count,
			const MultiwayPublicHistoryEntry* history,
			std::size_t history_count,
			const MultiwayActionDescriptor* legal_actions,
			std::size_t legal_action_count,
			MultiwayPublicIdentityInspection& output) noexcept
		{
			output = {};
			if (betting.seat_count < 2U || betting.seat_count > kMultiwayFixedMaxSeats ||
				(board_count != 0U && board == nullptr) ||
				(history_count != 0U && history == nullptr) ||
				(legal_action_count != 0U && legal_actions == nullptr) ||
				board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
				history_count > std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
				history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
				legal_action_count > std::numeric_limits<std::size_t>::max() / (2U * sizeof(std::uint64_t)) ||
				legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayActionDescriptor) ||
				!valid_schema_v2_history(history, history_count, betting.seat_count))
				return false;

			std::uint64_t history_hash = 0U;
			std::uint64_t public_state_hash = 0U;
			begin_fingerprint(history_hash);
			begin_fingerprint(public_state_hash);
			append_fixed_betting_fields(public_state_hash, betting);
			append_cards_field(public_state_hash, FingerprintField::Board, board, board_count);
			append_history_pair(history_hash, public_state_hash, history, history_count);
			append_action_menu(public_state_hash, legal_actions, legal_action_count);
			output = { non_zero(history_hash), { non_zero(public_state_hash) }, true };
			return true;
		}

	} // namespace

	MultiwayPublicStateView MultiwayPublicBuilder::view_of(
		const MultiwayPublicStateDescriptor& state) noexcept
	{
		return {
			&state.id,
			&state.parent_id,
			&state.incoming_edge,
			&state.canonical_history_id,
			&state.betting,
			nullptr,
			state.board.data(),
			state.board.size(),
			&state.board_runout,
			state.history.data(),
			state.history.size(),
			state.legal_actions.data(),
			state.legal_actions.size(),
		};
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::materialize(
		const MultiwayPublicStateView& view)
	{
		MultiwayPublicStateDescriptor result;
		if (view.id == nullptr || view.parent_id == nullptr || view.incoming_edge == nullptr ||
			view.canonical_history_id == nullptr ||
			((view.betting == nullptr) == (view.fixed_betting == nullptr)) ||
			view.board_runout == nullptr ||
			(view.board_count != 0U && view.board == nullptr) ||
			(view.history_count != 0U && view.history == nullptr) ||
			(view.legal_action_count != 0U && view.legal_actions == nullptr) ||
			view.board_count > 5U ||
			view.board_count > result.board.max_size() ||
			view.board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
			view.history_count > result.history.max_size() ||
			view.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
			view.legal_action_count > result.legal_actions.max_size() ||
			view.legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayActionDescriptor))
		{
			throw std::invalid_argument("multiway public state view is incomplete");
		}
		result.id = *view.id;
		result.parent_id = *view.parent_id;
		result.incoming_edge = *view.incoming_edge;
		result.canonical_history_id = *view.canonical_history_id;
		if (view.betting != nullptr)
			result.betting = *view.betting;
		else
			result.betting = make_multiway_betting_snapshot(*view.fixed_betting);
		result.board_runout = *view.board_runout;
		if (view.board_count != 0U)
			result.board.assign(view.board, view.board + view.board_count);
		if (view.history_count != 0U)
			result.history.assign(view.history, view.history + view.history_count);
		if (view.legal_action_count != 0U)
			result.legal_actions.assign(view.legal_actions, view.legal_actions + view.legal_action_count);
		return result;
	}

	std::vector<MultiwayActionDescriptor> MultiwayPublicBuilder::canonicalize_action_menu(
		const MultiwayBettingSnapshot& betting,
		std::vector<MultiwayActionDescriptor> menu)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.canonicalize_action_menu");
		const auto state = MultiwayState::from_snapshot(betting);
		if (state.current_player() < 0)
		{
			if (!menu.empty())
				throw std::invalid_argument("multiway public builder has actions without an actor");
			return menu;
		}
		const auto actor = static_cast<std::size_t>(state.current_player());
		const auto legal = state.legal_actions();
		for (auto& candidate : menu)
		{
			if (candidate.target_street_contribution < 0 || std::find(legal.begin(), legal.end(), candidate.action) == legal.end())
			{
				throw std::invalid_argument("multiway public builder menu contains an illegal action");
			}
			const auto successor = state.apply(candidate.action, candidate.target_street_contribution);
			candidate.action_index = 0U;
			candidate.target_street_contribution = successor.street_contributions()[actor];
			candidate.action_menu_id = 0U;
		}
		std::sort(menu.begin(), menu.end(), action_less);
		menu.erase(std::unique(menu.begin(), menu.end(), same_action_target), menu.end());
		const auto menu_id = stable_action_menu_id(menu);
		for (std::size_t index = 0U; index < menu.size(); ++index)
		{
			menu[index].action_index = static_cast<std::uint32_t>(index);
			menu[index].action_menu_id = menu_id;
		}
		return menu;
	}

	std::uint64_t MultiwayPublicBuilder::stable_action_menu_id(
		const std::vector<MultiwayActionDescriptor>& canonical_menu) noexcept
	{
		return stable_action_menu_id(canonical_menu.data(), canonical_menu.size());
	}

	std::uint64_t MultiwayPublicBuilder::stable_action_menu_id(
		const MultiwayActionDescriptor* canonical_menu,
		std::size_t action_count) noexcept
	{
		if ((action_count != 0U && canonical_menu == nullptr) ||
			action_count > std::numeric_limits<std::size_t>::max() /
				(2U * sizeof(std::uint64_t)) ||
			action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayActionDescriptor))
			return 0U;
		std::uint64_t hash = 0U;
		begin_fingerprint(hash);
		append_action_menu(hash, canonical_menu, action_count);
		return non_zero(hash);
	}

	std::vector<MultiwayActionDescriptor> MultiwayPublicBuilder::make_legal_actions(
		const MultiwayBettingSnapshot& betting,
		const std::vector<int>& target_street_contributions)
	{
		const auto state = MultiwayState::from_snapshot(betting);
		const auto actions = state.legal_actions();
		if (actions.size() != target_street_contributions.size())
		{
			throw std::invalid_argument("multiway public builder targets must match legal action kinds");
		}

		std::vector<MultiwayActionDescriptor> result;
		result.reserve(actions.size());
		for (std::size_t index = 0; index < actions.size(); ++index)
		{
			result.push_back({ actions[index], 0U, target_street_contributions[index], 0U });
		}
		return canonicalize_action_menu(betting, std::move(result));
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_root(
		const MultiwayBettingSnapshot& betting,
		std::vector<std::uint8_t> board,
		std::vector<MultiwayActionDescriptor> legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_root");
		const auto state = MultiwayState::from_snapshot(betting);
		if (state.current_player() < 0)
		{
			throw std::invalid_argument("multiway public builder root requires an acting seat");
		}
		canonicalize_board(board);

		MultiwayPublicStateDescriptor root;
		root.betting = betting;
		root.board = std::move(board);
		root.board_runout = runout_state(state, root.board.size());
		root.legal_actions = canonicalize_action_menu(root.betting, std::move(legal_actions));
		root.canonical_history_id = stable_history_id(root.history);
		root.id = { stable_public_state_id(root.betting, root.board, root.history, root.legal_actions) };
		return root;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_action_child(
		const MultiwayPublicStateDescriptor& parent,
		std::uint32_t action_index,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_action_child");
		const auto parent_state = MultiwayState::from_snapshot(parent.betting);
		if (parent_state.current_player() < 0 || action_index >= parent.legal_actions.size())
		{
			throw std::invalid_argument("multiway public builder action child has no selected legal action");
		}
		const auto& action = parent.legal_actions[action_index];
		if (action.action_index != action_index)
		{
			throw std::invalid_argument("multiway public builder action indices must be contiguous");
		}

		return make_action_child(
			parent,
			action_index,
			parent_state.apply(action.action, action.target_street_contribution).snapshot(),
			std::move(child_legal_actions));
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_action_child(
		const MultiwayPublicStateDescriptor& parent,
		std::uint32_t action_index,
		MultiwayBettingSnapshot child_betting,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_action_child_with_snapshot");
		const auto parent_state = MultiwayState::from_snapshot(parent.betting);
		if (parent_state.current_player() < 0 || action_index >= parent.legal_actions.size())
		{
			throw std::invalid_argument("multiway public builder action child has no selected legal action");
		}
		const auto& action = parent.legal_actions[action_index];
		if (action.action_index != action_index)
		{
			throw std::invalid_argument("multiway public builder action indices must be contiguous");
		}

		MultiwayPublicStateDescriptor child;
		child.parent_id = parent.id;
		child.incoming_edge.kind = MultiwayPublicParentEdgeKind::BettingAction;
		child.incoming_edge.action = action;
		child.betting = std::move(child_betting);
		child.board = parent.board;
		canonicalize_board(child.board);
		if (child.board.size() > 5U)
		{
			throw std::invalid_argument("multiway public builder has an oversized board");
		}
		child.history = parent.history;
		canonicalize_history(child.history);
		child.history.push_back({ parent_state.current_player(), action });
		child.history.back().action.action_index = 0U;
		const auto child_state = make_multiway_fixed_state(child.betting);
		child.board_runout = {
			static_cast<std::uint8_t>(5U - child.board.size()),
			child_state.next_node_kind() == MultiwayNextNodeKind::BoardRunout
		};
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate parent and child identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_action_child(
		const MultiwayPublicStateDescriptor& parent,
		std::uint32_t action_index,
		MultiwayBettingSnapshot child_betting,
		const MultiwayActionDescriptor* child_legal_actions,
		std::size_t child_action_count)
	{
		if ((child_action_count != 0U && child_legal_actions == nullptr) ||
			child_action_count > std::numeric_limits<std::size_t>::max() /
				(2U * sizeof(std::uint64_t)) ||
			child_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayActionDescriptor))
		{
			throw std::invalid_argument("multiway public builder received an invalid action scratch view");
		}
		std::vector<MultiwayActionDescriptor> actions;
		if (child_action_count > actions.max_size())
			throw std::invalid_argument("multiway public builder child action menu is oversized");
		actions.reserve(child_action_count);
		if (child_action_count != 0U)
			actions.assign(child_legal_actions, child_legal_actions + child_action_count);
		return make_action_child(parent, action_index, std::move(child_betting), std::move(actions));
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_action_child(
		const MultiwayPublicStateView& parent,
		std::uint32_t action_index,
		MultiwayBettingSnapshot child_betting,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_action_child_from_view");
		if (parent.id == nullptr || (parent.betting == nullptr) == (parent.fixed_betting == nullptr) ||
			(parent.board_count != 0U && parent.board == nullptr) ||
			(parent.history_count != 0U && parent.history == nullptr) ||
			(parent.legal_action_count != 0U && parent.legal_actions == nullptr) ||
			parent.board_count > 5U ||
			parent.board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
			parent.history_count >= std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
			parent.history_count >= static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
			parent.legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayActionDescriptor) ||
			parent.legal_action_count > std::numeric_limits<std::size_t>::max() / (2U * sizeof(std::uint64_t)))
		{
			throw std::invalid_argument("multiway public builder received an invalid parent view");
		}
		if (child_legal_actions.size() > std::numeric_limits<std::size_t>::max() /
			(2U * sizeof(std::uint64_t)) ||
			child_legal_actions.size() > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayActionDescriptor))
		{
			throw std::invalid_argument("multiway public builder child action menu is oversized");
		}
		PlayerId parent_actor = -1;
		if (parent.betting != nullptr)
			parent_actor = MultiwayState::from_snapshot(*parent.betting).current_player();
		else
		{
			parent.fixed_betting->validate();
			parent_actor = parent.fixed_betting->current_player;
		}
		if (parent_actor < 0 || action_index >= parent.legal_action_count)
		{
			throw std::invalid_argument("multiway public builder action child has no selected legal action");
		}
		const auto& action = parent.legal_actions[action_index];
		if (action.action_index != action_index)
		{
			throw std::invalid_argument("multiway public builder action indices must be contiguous");
		}

		MultiwayPublicStateDescriptor child;
		child.parent_id = *parent.id;
		child.incoming_edge.kind = MultiwayPublicParentEdgeKind::BettingAction;
		child.incoming_edge.action = action;
		child.betting = std::move(child_betting);
		if (parent.board_count != 0U)
			child.board.assign(parent.board, parent.board + parent.board_count);
		canonicalize_board(child.board);
		if (parent.history_count != 0U)
			child.history.assign(parent.history, parent.history + parent.history_count);
		canonicalize_history(child.history);
		child.history.push_back({ parent_actor, action });
		child.history.back().action.action_index = 0U;
		const auto child_state = make_multiway_fixed_state(child.betting);
		child.board_runout = {
			static_cast<std::uint8_t>(5U - child.board.size()),
			child_state.next_node_kind() == MultiwayNextNodeKind::BoardRunout
		};
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == *parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate parent and child identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_action_child(
		const MultiwayPublicStateView& parent,
		std::uint32_t action_index,
		MultiwayBettingSnapshot child_betting,
		const MultiwayActionDescriptor* child_legal_actions,
		std::size_t child_action_count)
	{
		if ((child_action_count != 0U && child_legal_actions == nullptr) ||
			child_action_count > std::numeric_limits<std::size_t>::max() /
				(2U * sizeof(std::uint64_t)) ||
			child_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayActionDescriptor))
		{
			throw std::invalid_argument("multiway public builder received an invalid action scratch view");
		}
		std::vector<MultiwayActionDescriptor> actions;
		actions.reserve(child_action_count);
		if (child_action_count != 0U)
			actions.assign(child_legal_actions, child_legal_actions + child_action_count);
		return make_action_child(parent, action_index, std::move(child_betting), std::move(actions));
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_board_chance_child(
		const MultiwayPublicStateDescriptor& parent,
		const MultiwayPublicBoardChanceEdge& edge,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_board_chance_child");
		if (edge.parent_id != parent.id || edge.incoming_edge.kind != MultiwayPublicParentEdgeKind::BoardChance)
		{
			throw std::invalid_argument("multiway public builder board chance edge has the wrong parent");
		}
		MultiwayPublicStateDescriptor child;
		child.parent_id = parent.id;
		child.incoming_edge = edge.incoming_edge;
		child.betting = parent.betting;
		child.board = edge.chance.board;
		canonicalize_board(child.board);
		canonicalize_board_chance_edge(child.incoming_edge, parent.board, child.board);
		child.board_runout = edge.chance.board_runout;
		child.history = parent.history;
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate chance identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_board_chance_child(
		const MultiwayPublicStateDescriptor& parent,
		const MultiwaySampledPublicBoardChance& edge,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_sampled_chance_child");
		if (edge.parent_id != parent.id || (edge.dealt_card_count != 1U && edge.dealt_card_count != 3U) || edge.board_count == 0U || edge.board_count > edge.board.size() || edge.dealt_card_count > edge.board_count || !std::isfinite(edge.probability) || edge.probability <= 0.0 || edge.probability > 1.0)
		{
			throw std::invalid_argument("multiway public builder sampled chance edge is invalid");
		}
		MultiwayPublicStateDescriptor child;
		child.parent_id = parent.id;
		child.incoming_edge.kind = MultiwayPublicParentEdgeKind::BoardChance;
		child.betting = parent.betting;
		child.board.assign(edge.board.begin(), edge.board.begin() + edge.board_count);
		canonicalize_board(child.board);
		canonicalize_board_chance_edge(child.incoming_edge, parent.board, child.board);
		child.board_runout = edge.board_runout;
		child.history = parent.history;
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate sampled chance identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_street_transition_child(
		const MultiwayPublicStateDescriptor& parent,
		const MultiwayPublicStreetTransition& transition,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_street_transition_child");
		if (transition.parent_id != parent.id || transition.incoming_edge.kind != MultiwayPublicParentEdgeKind::StreetTransition)
		{
			throw std::invalid_argument("multiway public builder street transition has the wrong parent");
		}
		MultiwayPublicStateDescriptor child;
		child.parent_id = parent.id;
		child.incoming_edge = transition.incoming_edge;
		child.betting = transition.transition.betting;
		child.board = transition.transition.board;
		canonicalize_board(child.board);
		child.incoming_edge.transition_board = child.board;
		child.board_runout = transition.transition.board_runout;
		child.history = parent.history;
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate street-transition identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_board_chance_child(
		const MultiwayPublicStateView& parent,
		const MultiwayPublicBoardChanceEdge& edge,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_board_chance_child_from_view");
		MultiwayPublicStateDescriptor child;
		if (parent.id == nullptr || (parent.betting == nullptr) == (parent.fixed_betting == nullptr) ||
			(parent.board_count != 0U && parent.board == nullptr) ||
			(parent.history_count != 0U && parent.history == nullptr) ||
			parent.board_count > 5U ||
			parent.board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
			parent.history_count > std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
			parent.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
			parent.history_count > child.history.max_size())
		{
			throw std::invalid_argument("multiway public builder received an invalid chance parent view");
		}
		if (edge.parent_id != *parent.id || edge.incoming_edge.kind != MultiwayPublicParentEdgeKind::BoardChance)
		{
			throw std::invalid_argument("multiway public builder board chance edge has the wrong parent");
		}

		child.parent_id = *parent.id;
		child.incoming_edge = edge.incoming_edge;
		if (parent.betting != nullptr)
			child.betting = *parent.betting;
		else
			child.betting = make_multiway_betting_snapshot(*parent.fixed_betting);
		std::vector<std::uint8_t> parent_board;
		if (parent.board_count != 0U)
			parent_board.assign(parent.board, parent.board + parent.board_count);
		canonicalize_board(parent_board);
		child.board = edge.chance.board;
		canonicalize_board(child.board);
		canonicalize_board_chance_edge(child.incoming_edge, parent_board, child.board);
		child.board_runout = edge.chance.board_runout;
		if (parent.history_count != 0U)
			child.history.assign(parent.history, parent.history + parent.history_count);
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == *parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate chance identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_board_chance_child(
		const MultiwayPublicStateView& parent,
		const MultiwaySampledPublicBoardChance& edge,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_sampled_chance_child_from_view");
		MultiwayPublicStateDescriptor child;
		if (parent.id == nullptr || (parent.betting == nullptr) == (parent.fixed_betting == nullptr) ||
			(parent.board_count != 0U && parent.board == nullptr) ||
			(parent.history_count != 0U && parent.history == nullptr) ||
			parent.board_count > 5U ||
			parent.board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
			parent.history_count > std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
			parent.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
			parent.history_count > child.history.max_size())
		{
			throw std::invalid_argument("multiway public builder received an invalid sampled chance parent view");
		}
		if (edge.parent_id != *parent.id ||
			(edge.dealt_card_count != 1U && edge.dealt_card_count != 3U) ||
			edge.board_count == 0U || edge.board_count > edge.board.size() ||
			edge.dealt_card_count > edge.board_count || !std::isfinite(edge.probability) ||
			edge.probability <= 0.0 || edge.probability > 1.0)
		{
			throw std::invalid_argument("multiway public builder sampled chance edge is invalid");
		}

		child.parent_id = *parent.id;
		child.incoming_edge.kind = MultiwayPublicParentEdgeKind::BoardChance;
		if (parent.betting != nullptr)
			child.betting = *parent.betting;
		else
			child.betting = make_multiway_betting_snapshot(*parent.fixed_betting);
		std::vector<std::uint8_t> parent_board;
		if (parent.board_count != 0U)
			parent_board.assign(parent.board, parent.board + parent.board_count);
		canonicalize_board(parent_board);
		child.board.assign(edge.board.begin(), edge.board.begin() + edge.board_count);
		canonicalize_board(child.board);
		canonicalize_board_chance_edge(child.incoming_edge, parent_board, child.board);
		child.board_runout = edge.board_runout;
		if (parent.history_count != 0U)
			child.history.assign(parent.history, parent.history + parent.history_count);
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == *parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate sampled chance identity");
		}
		return child;
	}

	MultiwayPublicStateDescriptor MultiwayPublicBuilder::make_street_transition_child(
		const MultiwayPublicStateView& parent,
		const MultiwayPublicStreetTransition& transition,
		std::vector<MultiwayActionDescriptor> child_legal_actions)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.make_street_transition_child_from_view");
		MultiwayPublicStateDescriptor child;
		if (parent.id == nullptr || (parent.history_count != 0U && parent.history == nullptr) ||
			parent.history_count > std::numeric_limits<std::size_t>::max() / (4U * sizeof(std::uint64_t)) ||
			parent.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(MultiwayPublicHistoryEntry) ||
			parent.history_count > child.history.max_size())
		{
			throw std::invalid_argument("multiway public builder received an invalid street parent view");
		}
		if (transition.parent_id != *parent.id ||
			transition.incoming_edge.kind != MultiwayPublicParentEdgeKind::StreetTransition)
		{
			throw std::invalid_argument("multiway public builder street transition has the wrong parent");
		}
		child.parent_id = *parent.id;
		child.incoming_edge = transition.incoming_edge;
		child.betting = transition.transition.betting;
		child.board = transition.transition.board;
		canonicalize_board(child.board);
		child.incoming_edge.transition_board = child.board;
		child.board_runout = transition.transition.board_runout;
		if (parent.history_count != 0U)
			child.history.assign(parent.history, parent.history + parent.history_count);
		canonicalize_history(child.history);
		child.legal_actions = canonicalize_action_menu(child.betting, std::move(child_legal_actions));
		child.canonical_history_id = stable_history_id(child.history);
		child.id = { stable_public_state_id(child.betting, child.board, child.history, child.legal_actions) };
		if (child.id == *parent.id)
		{
			throw std::logic_error("multiway public builder produced a duplicate street-transition identity");
		}
		return child;
	}

	std::uint64_t MultiwayPublicBuilder::stable_history_id(
		const std::vector<MultiwayPublicHistoryEntry>& history) noexcept
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.stable_history_id");
		std::uint64_t hash = 0U;
		begin_fingerprint(hash);
		append_history(hash, history);
		return non_zero(hash);
	}

	std::uint64_t MultiwayPublicBuilder::stable_history_id(
		const MultiwayPublicStateView& view) noexcept
	{
		if (view.history_count != 0U && view.history == nullptr)
			return 0U;
		if (view.history_count > std::numeric_limits<std::size_t>::max() /
			(4U * sizeof(std::uint64_t)))
			return 0U;
		if (view.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
			sizeof(MultiwayPublicHistoryEntry))
			return 0U;
		std::uint64_t hash = 0U;
		begin_fingerprint(hash);
		append_history(hash, view.history, view.history_count);
		return non_zero(hash);
	}

	std::uint64_t MultiwayPublicBuilder::stable_public_state_id(
		const MultiwayBettingSnapshot& betting,
		const std::vector<std::uint8_t>& board,
		const std::vector<MultiwayPublicHistoryEntry>& history,
		const std::vector<MultiwayActionDescriptor>& legal_actions) noexcept
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.stable_public_state_id");
		std::uint64_t hash = 0U;
		begin_fingerprint(hash);
		append_ints_field(hash, FingerprintField::BettingStacks, betting.stacks);
		append_ints_field(hash, FingerprintField::BettingContributions, betting.contributions);
		append_ints_field(hash, FingerprintField::BettingStreetContributions, betting.street_contributions);
		append_bools_field(hash, FingerprintField::BettingFolded, betting.folded);
		append_bools_field(hash, FingerprintField::BettingAllIn, betting.all_in);
		append_bools_field(hash, FingerprintField::BettingMayRaise, betting.may_raise);
		append_bools_field(hash, FingerprintField::BettingPending, betting.pending);
		append_bools_field(hash, FingerprintField::BettingHasActed, betting.has_acted);
		append_ints_field(hash, FingerprintField::BettingFaced, betting.bet_faced_when_acted);
		append_i64_field(hash, FingerprintField::CurrentPlayer, betting.current_player);
		append_i64_field(hash, FingerprintField::LastAggressor, betting.last_aggressor);
		append_i64_field(hash, FingerprintField::CurrentBet, betting.current_bet);
		append_i64_field(hash, FingerprintField::LastFullRaise, betting.last_full_raise_size);
		append_i64_field(hash, FingerprintField::BigBlind, betting.big_blind);
		append_u64_field(hash, FingerprintField::Street, static_cast<std::uint64_t>(betting.street));
		append_cards_field(hash, FingerprintField::Board, board);
		append_history(hash, history);
		append_action_menu(hash, legal_actions);
		return non_zero(hash);
	}

	std::uint64_t MultiwayPublicBuilder::stable_public_state_id(
		const MultiwayPublicStateView& view) noexcept
	{
		if ((view.betting == nullptr) == (view.fixed_betting == nullptr) ||
			(view.board_count != 0U && view.board == nullptr) ||
			(view.history_count != 0U && view.history == nullptr) ||
			(view.legal_action_count != 0U && view.legal_actions == nullptr) ||
			view.board_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint8_t) ||
			view.history_count > std::numeric_limits<std::size_t>::max() /
				(4U * sizeof(std::uint64_t)) ||
			view.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayPublicHistoryEntry) ||
			view.legal_action_count > std::numeric_limits<std::size_t>::max() /
				(2U * sizeof(std::uint64_t)) ||
			view.legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
				sizeof(MultiwayActionDescriptor))
			return 0U;
		if (view.fixed_betting != nullptr &&
			(view.fixed_betting->seat_count < 2U || view.fixed_betting->seat_count > kMultiwayFixedMaxSeats))
			return 0U;
		std::uint64_t hash = 0U;
		begin_fingerprint(hash);
		if (view.betting != nullptr)
		{
			const auto& betting = *view.betting;
			append_ints_field(hash, FingerprintField::BettingStacks, betting.stacks);
			append_ints_field(hash, FingerprintField::BettingContributions, betting.contributions);
			append_ints_field(hash, FingerprintField::BettingStreetContributions, betting.street_contributions);
			append_bools_field(hash, FingerprintField::BettingFolded, betting.folded);
			append_bools_field(hash, FingerprintField::BettingAllIn, betting.all_in);
			append_bools_field(hash, FingerprintField::BettingMayRaise, betting.may_raise);
			append_bools_field(hash, FingerprintField::BettingPending, betting.pending);
			append_bools_field(hash, FingerprintField::BettingHasActed, betting.has_acted);
			append_ints_field(hash, FingerprintField::BettingFaced, betting.bet_faced_when_acted);
			append_i64_field(hash, FingerprintField::CurrentPlayer, betting.current_player);
			append_i64_field(hash, FingerprintField::LastAggressor, betting.last_aggressor);
			append_i64_field(hash, FingerprintField::CurrentBet, betting.current_bet);
			append_i64_field(hash, FingerprintField::LastFullRaise, betting.last_full_raise_size);
			append_i64_field(hash, FingerprintField::BigBlind, betting.big_blind);
			append_u64_field(hash, FingerprintField::Street, static_cast<std::uint64_t>(betting.street));
		}
		else
			append_fixed_betting_fields(hash, *view.fixed_betting);
		append_cards_field(hash, FingerprintField::Board, view.board, view.board_count);
		append_history(hash, view.history, view.history_count);
		append_action_menu(hash, view.legal_actions, view.legal_action_count);
		return non_zero(hash);
	}

	MultiwayPublicIdentityInspection MultiwayPublicBuilder::inspect_schema_v2_identity(
		const MultiwayBettingSnapshot& betting,
		const std::vector<std::uint8_t>& board,
		const std::vector<MultiwayPublicHistoryEntry>& history,
		const std::vector<MultiwayActionDescriptor>& legal_actions) noexcept
	{
		MultiwayPublicIdentityInspection output;
		(void)inspect_schema_v2_identity(betting, board, history, legal_actions, output);
		return output;
	}

	bool MultiwayPublicBuilder::inspect_schema_v2_identity(
		const MultiwayBettingSnapshot& betting,
		const std::vector<std::uint8_t>& board,
		const std::vector<MultiwayPublicHistoryEntry>& history,
		const std::vector<MultiwayActionDescriptor>& legal_actions,
		MultiwayPublicIdentityInspection& output) noexcept
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.inspect_schema_v2");
		output = {};
		if (!valid_schema_v2_history(history, betting.stacks.size()))
			return false;

		std::uint64_t history_hash = 0U;
		std::uint64_t public_state_hash = 0U;
		begin_fingerprint(history_hash);
		begin_fingerprint(public_state_hash);
		append_ints_field(public_state_hash, FingerprintField::BettingStacks, betting.stacks);
		append_ints_field(public_state_hash, FingerprintField::BettingContributions, betting.contributions);
		append_ints_field(public_state_hash, FingerprintField::BettingStreetContributions, betting.street_contributions);
		append_bools_field(public_state_hash, FingerprintField::BettingFolded, betting.folded);
		append_bools_field(public_state_hash, FingerprintField::BettingAllIn, betting.all_in);
		append_bools_field(public_state_hash, FingerprintField::BettingMayRaise, betting.may_raise);
		append_bools_field(public_state_hash, FingerprintField::BettingPending, betting.pending);
		append_bools_field(public_state_hash, FingerprintField::BettingHasActed, betting.has_acted);
		append_ints_field(public_state_hash, FingerprintField::BettingFaced, betting.bet_faced_when_acted);
		append_i64_field(public_state_hash, FingerprintField::CurrentPlayer, betting.current_player);
		append_i64_field(public_state_hash, FingerprintField::LastAggressor, betting.last_aggressor);
		append_i64_field(public_state_hash, FingerprintField::CurrentBet, betting.current_bet);
		append_i64_field(public_state_hash, FingerprintField::LastFullRaise, betting.last_full_raise_size);
		append_i64_field(public_state_hash, FingerprintField::BigBlind, betting.big_blind);
		append_u64_field(public_state_hash, FingerprintField::Street, static_cast<std::uint64_t>(betting.street));
		append_cards_field(public_state_hash, FingerprintField::Board, board);

		const auto history_bytes = history.size() * 4U * sizeof(std::uint64_t);
		append_field_prefix(history_hash, FingerprintField::History, history_bytes);
		append_field_prefix(public_state_hash, FingerprintField::History, history_bytes);
#define TEXAS_APPEND_DUAL_FNV(value)                                                             \
	do                                                                                           \
	{                                                                                            \
		const auto encoded = static_cast<std::uint64_t>(value);                                  \
		const auto byte0 = static_cast<std::uint8_t>(encoded);                                   \
		history_hash = (history_hash ^ byte0) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte0) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte1 = static_cast<std::uint8_t>(encoded >> 8U);                             \
		history_hash = (history_hash ^ byte1) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte1) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte2 = static_cast<std::uint8_t>(encoded >> 16U);                            \
		history_hash = (history_hash ^ byte2) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte2) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte3 = static_cast<std::uint8_t>(encoded >> 24U);                            \
		history_hash = (history_hash ^ byte3) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte3) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte4 = static_cast<std::uint8_t>(encoded >> 32U);                            \
		history_hash = (history_hash ^ byte4) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte4) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte5 = static_cast<std::uint8_t>(encoded >> 40U);                            \
		history_hash = (history_hash ^ byte5) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte5) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte6 = static_cast<std::uint8_t>(encoded >> 48U);                            \
		history_hash = (history_hash ^ byte6) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte6) * texas::core::fingerprint::FNV1A_PRIME; \
		const auto byte7 = static_cast<std::uint8_t>(encoded >> 56U);                            \
		history_hash = (history_hash ^ byte7) * texas::core::fingerprint::FNV1A_PRIME;           \
		public_state_hash = (public_state_hash ^ byte7) * texas::core::fingerprint::FNV1A_PRIME; \
	}                                                                                            \
	while (false)
		for (const auto& entry : history)
		{
			TEXAS_APPEND_DUAL_FNV(static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.actor)));
			TEXAS_APPEND_DUAL_FNV(static_cast<std::uint64_t>(entry.action.action));
			TEXAS_APPEND_DUAL_FNV(static_cast<std::uint64_t>(static_cast<std::int64_t>(entry.action.target_street_contribution)));
			TEXAS_APPEND_DUAL_FNV(entry.action.action_menu_id);
		}
#undef TEXAS_APPEND_DUAL_FNV
		append_action_menu(public_state_hash, legal_actions);
		output = {
			non_zero(history_hash),
			{ non_zero(public_state_hash) },
			true,
		};
		return true;
	}

	MultiwayPublicIdentityInspection MultiwayPublicBuilder::inspect_schema_v2_identity(
		const MultiwayPublicStateView& view) noexcept
	{
		MultiwayPublicIdentityInspection output;
		(void)inspect_schema_v2_identity(view, output);
		return output;
	}

	bool MultiwayPublicBuilder::inspect_schema_v2_identity(
		const MultiwayPublicStateView& view,
		MultiwayPublicIdentityInspection& output) noexcept
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.identity.inspect_schema_v2_view");
		output = {};
		if ((view.betting == nullptr) == (view.fixed_betting == nullptr))
			return false;
		if (view.betting != nullptr)
		{
			return inspect_schema_v2_identity_raw(
				*view.betting,
				view.board,
				view.board_count,
				view.history,
				view.history_count,
				view.legal_actions,
				view.legal_action_count,
				output);
		}
		return inspect_schema_v2_identity_raw(
			*view.fixed_betting,
			view.board,
			view.board_count,
			view.history,
			view.history_count,
			view.legal_actions,
			view.legal_action_count,
			output);
	}

	std::uint64_t MultiwayPublicBuilder::stable_lossless_current_round_key(
		const MultiwayBettingSnapshot& betting,
		const std::vector<std::uint8_t>& board,
		const std::vector<MultiwayPublicHistoryEntry>& history,
		const std::vector<MultiwayActionDescriptor>& legal_actions) noexcept
	{
		return stable_public_state_id(betting, board, history, legal_actions);
	}

} // namespace texas::solver::multiway
