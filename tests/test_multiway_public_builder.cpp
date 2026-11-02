#include "solver/multiway/abstraction/multiway_action_abstraction.hpp"
#include "solver/multiway/abstraction/multiway_public_builder.hpp"
#include "test_harness.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
	template <class State, class = void>
	struct has_borrowable_public_state_view : std::false_type
	{
	};

	template <class State>
	struct has_borrowable_public_state_view<State, std::void_t<decltype(
		texas::MultiwayPublicBuilder::view_of(std::declval<State>()))>> : std::true_type
	{
	};

	static_assert(has_borrowable_public_state_view<const texas::MultiwayPublicStateDescriptor&>::value);
	static_assert(!has_borrowable_public_state_view<texas::MultiwayPublicStateDescriptor&&>::value);
	static_assert(!has_borrowable_public_state_view<const texas::MultiwayPublicStateDescriptor&&>::value);

	texas::MultiwayBettingSnapshot root_snapshot()
	{
		texas::MultiwayGameConfig config;
		config.starting_stacks = { 1000, 1000, 1000 };
		config.initial_contributions = { 0, 0, 0 };
		config.initial_street_contributions = { 0, 0, 0 };
		config.first_player = 0;
		config.big_blind = 100;
		config.street = texas::Street::Flop;
		return texas::MultiwayState::initial(config).snapshot();
	}

	void expect_same_public_state(
		const texas::MultiwayPublicStateDescriptor& left,
		const texas::MultiwayPublicStateDescriptor& right)
	{
		EXPECT_EQ(left.id, right.id);
		EXPECT_EQ(left.parent_id, right.parent_id);
		EXPECT_EQ(left.incoming_edge.kind, right.incoming_edge.kind);
		EXPECT_EQ(left.incoming_edge.action, right.incoming_edge.action);
		EXPECT_EQ(left.incoming_edge.dealt_card, right.incoming_edge.dealt_card);
		EXPECT_EQ(left.incoming_edge.dealt_cards, right.incoming_edge.dealt_cards);
		EXPECT_EQ(left.incoming_edge.transition_board, right.incoming_edge.transition_board);
		EXPECT_EQ(left.canonical_history_id, right.canonical_history_id);
		EXPECT_EQ(left.betting.stacks, right.betting.stacks);
		EXPECT_EQ(left.betting.contributions, right.betting.contributions);
		EXPECT_EQ(left.betting.street_contributions, right.betting.street_contributions);
		EXPECT_EQ(left.betting.folded, right.betting.folded);
		EXPECT_EQ(left.betting.all_in, right.betting.all_in);
		EXPECT_EQ(left.betting.may_raise, right.betting.may_raise);
		EXPECT_EQ(left.betting.pending, right.betting.pending);
		EXPECT_EQ(left.betting.has_acted, right.betting.has_acted);
		EXPECT_EQ(left.betting.bet_faced_when_acted, right.betting.bet_faced_when_acted);
		EXPECT_EQ(left.betting.current_player, right.betting.current_player);
		EXPECT_EQ(left.betting.last_aggressor, right.betting.last_aggressor);
		EXPECT_EQ(left.betting.current_bet, right.betting.current_bet);
		EXPECT_EQ(left.betting.last_full_raise_size, right.betting.last_full_raise_size);
		EXPECT_EQ(left.betting.big_blind, right.betting.big_blind);
		EXPECT_EQ(left.betting.street, right.betting.street);
		EXPECT_EQ(left.board, right.board);
		EXPECT_EQ(left.board_runout, right.board_runout);
		EXPECT_EQ(left.history, right.history);
		EXPECT_EQ(left.legal_actions, right.legal_actions);
	}

	void expect_view_identity_matches(const texas::MultiwayPublicStateDescriptor& state)
	{
		const auto view = texas::MultiwayPublicBuilder::view_of(state);
		texas::MultiwayPublicIdentityInspection inspection;
		EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(view, inspection));
		EXPECT_EQ(inspection.canonical_history_id, state.canonical_history_id);
		EXPECT_EQ(inspection.public_state_id, state.id);
		EXPECT_EQ(texas::MultiwayPublicBuilder::stable_history_id(view), state.canonical_history_id);
		EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(view), state.id.value);
		EXPECT_EQ(
			texas::MultiwayPublicBuilder::stable_action_menu_id(view.legal_actions, view.legal_action_count),
			texas::MultiwayPublicBuilder::stable_action_menu_id(state.legal_actions));
	}

} // namespace

TEST_CASE(multiway_public_builder_borrowed_view_matches_owning_descriptor)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(9U, 2U), texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U) }, menu);
	const auto view = texas::MultiwayPublicBuilder::view_of(root);
	const auto materialized = texas::MultiwayPublicBuilder::materialize(view);
	expect_same_public_state(root, materialized);

	const auto owning_identity = texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, root.history, root.legal_actions);
	texas::MultiwayPublicIdentityInspection view_identity;
	EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(view, view_identity));
	EXPECT_EQ(view_identity.canonical_history_id, owning_identity.canonical_history_id);
	EXPECT_EQ(view_identity.public_state_id, owning_identity.public_state_id);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_history_id(view),
		texas::MultiwayPublicBuilder::stable_history_id(root.history));
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(view),
		texas::MultiwayPublicBuilder::stable_public_state_id(
			root.betting, root.board, root.history, root.legal_actions));
	EXPECT_EQ(
		texas::MultiwayPublicBuilder::stable_action_menu_id(view.legal_actions, view.legal_action_count),
		texas::MultiwayPublicBuilder::stable_action_menu_id(root.legal_actions));
	const auto fixed_betting = texas::make_multiway_fixed_state(root.betting);
	auto fixed_view = view;
	fixed_view.betting = nullptr;
	fixed_view.fixed_betting = &fixed_betting;
	const auto fixed_materialized = texas::MultiwayPublicBuilder::materialize(fixed_view);
	expect_same_public_state(root, fixed_materialized);
	expect_view_identity_matches(fixed_materialized);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(fixed_view), root.id.value);
	texas::MultiwayPublicIdentityInspection fixed_inspection;
	EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(fixed_view, fixed_inspection));
	EXPECT_EQ(fixed_inspection.canonical_history_id, root.canonical_history_id);
	EXPECT_EQ(fixed_inspection.public_state_id, root.id);

	const auto child_snapshot = texas::MultiwayState::from_snapshot(root.betting)
								.apply(menu[1].action, menu[1].target_street_contribution)
								.snapshot();
	const auto child_menu = texas::MultiwayPublicBuilder::make_legal_actions(
		child_snapshot, { 0, 0, 500, 0 });
	const auto action_child = texas::MultiwayPublicBuilder::make_action_child(root, 1U, child_snapshot, child_menu);
	const auto view_action_child = texas::MultiwayPublicBuilder::make_action_child(
		view, 1U, child_snapshot, child_menu.data(), child_menu.size());
	expect_same_public_state(action_child, view_action_child);
	expect_view_identity_matches(view_action_child);
	const auto fixed_view_action_child = texas::MultiwayPublicBuilder::make_action_child(
		fixed_view, 1U, child_snapshot, child_menu);
	expect_same_public_state(action_child, fixed_view_action_child);
	const auto action_view = texas::MultiwayPublicBuilder::view_of(action_child);
	const auto action_materialized = texas::MultiwayPublicBuilder::materialize(action_view);
	expect_same_public_state(action_child, action_materialized);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_history_id(action_view), action_child.canonical_history_id);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(action_view), action_child.id.value);
}

TEST_CASE(multiway_public_builder_borrowed_views_cover_chance_street_and_terminal_children)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, menu);
	texas::MultiwaySampledPublicBoardChance sampled;
	sampled.parent_id = root.id;
	sampled.dealt_cards[0] = texas::card_to_int(2U, 3U);
	sampled.dealt_card_count = 1U;
	std::copy(root.board.begin(), root.board.end(), sampled.board.begin());
	sampled.board[3] = sampled.dealt_cards[0];
	sampled.board_count = 4U;
	sampled.board_runout = { 1U, false };
	sampled.probability = 1.0 / 47.0;
	const auto chance_child = texas::MultiwayPublicBuilder::make_board_chance_child(root, sampled, {});
	const auto view_chance_child = texas::MultiwayPublicBuilder::make_board_chance_child(
		texas::MultiwayPublicBuilder::view_of(root), sampled, {});
	expect_same_public_state(chance_child, view_chance_child);
	expect_view_identity_matches(view_chance_child);
	texas::MultiwayPublicBoardChanceEdge canonical_edge;
	canonical_edge.parent_id = root.id;
	canonical_edge.incoming_edge.kind = texas::MultiwayPublicParentEdgeKind::BoardChance;
	canonical_edge.chance.dealt_card = sampled.dealt_cards[0];
	canonical_edge.chance.dealt_cards = { sampled.dealt_cards[0] };
	canonical_edge.chance.board.assign(sampled.board.begin(), sampled.board.begin() + sampled.board_count);
	canonical_edge.chance.board_runout = sampled.board_runout;
	canonical_edge.chance.probability = sampled.probability;
	const auto canonical_chance_child = texas::MultiwayPublicBuilder::make_board_chance_child(
		root, canonical_edge, {});
	const auto view_canonical_chance_child = texas::MultiwayPublicBuilder::make_board_chance_child(
		texas::MultiwayPublicBuilder::view_of(root), canonical_edge, {});
	expect_same_public_state(canonical_chance_child, view_canonical_chance_child);
	const auto chance_copy = texas::MultiwayPublicBuilder::materialize(
		texas::MultiwayPublicBuilder::view_of(chance_child));
	expect_same_public_state(chance_child, chance_copy);
	expect_view_identity_matches(chance_child);

	texas::MultiwayGameConfig turn_config;
	turn_config.starting_stacks = { 1000, 1000, 1000 };
	turn_config.initial_contributions = { 0, 0, 0 };
	turn_config.initial_street_contributions = { 0, 0, 0 };
	turn_config.first_player = 0;
	turn_config.big_blind = 100;
	turn_config.street = texas::Street::Turn;
	const auto turn_snapshot = texas::MultiwayState::initial(turn_config).snapshot();
	const auto turn_menu = texas::MultiwayPublicBuilder::make_legal_actions(
		turn_snapshot, { 0, 250, 0 });
	texas::MultiwayPublicStreetTransition transition;
	transition.parent_id = chance_child.id;
	transition.incoming_edge.kind = texas::MultiwayPublicParentEdgeKind::StreetTransition;
	transition.transition.betting = turn_snapshot;
	transition.transition.board = chance_child.board;
	transition.transition.board_runout = { 1U, false };
	const auto street_child = texas::MultiwayPublicBuilder::make_street_transition_child(
		chance_child, transition, turn_menu);
	const auto view_street_child = texas::MultiwayPublicBuilder::make_street_transition_child(
		texas::MultiwayPublicBuilder::view_of(chance_child), transition, turn_menu);
	expect_same_public_state(street_child, view_street_child);
	expect_view_identity_matches(view_street_child);
	const auto street_copy = texas::MultiwayPublicBuilder::materialize(
		texas::MultiwayPublicBuilder::view_of(street_child));
	expect_same_public_state(street_child, street_copy);
	expect_view_identity_matches(street_child);

	texas::MultiwayGameConfig heads_up_config;
	heads_up_config.starting_stacks = { 1000, 1000 };
	heads_up_config.initial_contributions = { 0, 100 };
	heads_up_config.initial_street_contributions = { 0, 100 };
	heads_up_config.first_player = 0;
	heads_up_config.big_blind = 100;
	heads_up_config.street = texas::Street::Flop;
	const auto heads_up = texas::MultiwayState::initial(heads_up_config).snapshot();
	const auto heads_up_menu = texas::MultiwayPublicBuilder::make_legal_actions(heads_up, { 0, 100, 200, 1000 });
	const auto heads_up_root = texas::MultiwayPublicBuilder::make_root(heads_up, { 2U, 7U, 9U }, heads_up_menu);
	constexpr std::uint32_t fold_index = 0U;
	EXPECT_EQ(heads_up_menu[fold_index].action, texas::MultiwayAction::Fold);
	const auto folded = texas::MultiwayState::from_snapshot(heads_up)
					.apply(heads_up_menu[fold_index].action, heads_up_menu[fold_index].target_street_contribution)
					.snapshot();
	const auto terminal_child = texas::MultiwayPublicBuilder::make_action_child(
		heads_up_root, fold_index, folded, std::vector<texas::MultiwayActionDescriptor>{});
	const auto terminal_copy = texas::MultiwayPublicBuilder::materialize(
		texas::MultiwayPublicBuilder::view_of(terminal_child));
	expect_same_public_state(terminal_child, terminal_copy);
	expect_view_identity_matches(terminal_child);
}

TEST_CASE(multiway_public_builder_borrowed_view_rejects_incomplete_identity_input)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, menu);
	auto view = texas::MultiwayPublicBuilder::view_of(root);
	view.history = nullptr;
	view.history_count = 1U;
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_history_id(view), 0U);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(view), 0U);
	texas::MultiwayPublicIdentityInspection inspection;
	inspection.canonical_history_id = 99U;
	inspection.public_state_id.value = 99U;
	inspection.history_valid = true;
	EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(view, inspection));
	EXPECT_EQ(inspection.canonical_history_id, 0U);
	EXPECT_EQ(inspection.public_state_id.value, 0U);
	EXPECT_TRUE(!inspection.history_valid);
	EXPECT_THROW(texas::MultiwayPublicBuilder::materialize(view), std::invalid_argument);

	const auto child_snapshot = texas::MultiwayState::from_snapshot(root.betting)
								.apply(root.legal_actions[1].action, root.legal_actions[1].target_street_contribution)
								.snapshot();
	const auto child_menu = texas::MultiwayPublicBuilder::make_legal_actions(
		child_snapshot, { 0, 0, 500, 0 });
	const auto child = texas::MultiwayPublicBuilder::make_action_child(root, 1U, child_snapshot, child_menu);
	auto oversized_history_view = texas::MultiwayPublicBuilder::view_of(child);
	oversized_history_view.history_count = std::numeric_limits<std::size_t>::max();
	EXPECT_THROW(texas::MultiwayPublicBuilder::materialize(oversized_history_view), std::invalid_argument);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_history_id(oversized_history_view), 0U);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(oversized_history_view), 0U);
	texas::MultiwayPublicIdentityInspection oversized_history_inspection;
	EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		oversized_history_view, oversized_history_inspection));
	EXPECT_EQ(oversized_history_inspection.canonical_history_id, 0U);
	EXPECT_EQ(oversized_history_inspection.public_state_id.value, 0U);
	EXPECT_TRUE(!oversized_history_inspection.history_valid);
	auto oversized_menu_view = texas::MultiwayPublicBuilder::view_of(root);
	oversized_menu_view.legal_action_count = std::numeric_limits<std::size_t>::max();
	EXPECT_THROW(texas::MultiwayPublicBuilder::materialize(oversized_menu_view), std::invalid_argument);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_action_menu_id(
		oversized_menu_view.legal_actions, oversized_menu_view.legal_action_count), 0U);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(oversized_menu_view), 0U);
	texas::MultiwayPublicIdentityInspection oversized_menu_inspection;
	EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		oversized_menu_view, oversized_menu_inspection));
	EXPECT_EQ(oversized_menu_inspection.canonical_history_id, 0U);
	EXPECT_EQ(oversized_menu_inspection.public_state_id.value, 0U);
	EXPECT_TRUE(!oversized_menu_inspection.history_valid);
	auto oversized_board_view = texas::MultiwayPublicBuilder::view_of(root);
	oversized_board_view.board_count = std::numeric_limits<std::size_t>::max();
	EXPECT_THROW(texas::MultiwayPublicBuilder::materialize(oversized_board_view), std::invalid_argument);
	EXPECT_EQ(texas::MultiwayPublicBuilder::stable_public_state_id(oversized_board_view), 0U);
	texas::MultiwayPublicIdentityInspection oversized_board_inspection;
	EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		oversized_board_view, oversized_board_inspection));
	EXPECT_EQ(oversized_board_inspection.canonical_history_id, 0U);
	EXPECT_EQ(oversized_board_inspection.public_state_id.value, 0U);
	EXPECT_TRUE(!oversized_board_inspection.history_valid);
}

TEST_CASE(multiway_public_builder_creates_replayable_action_child)
{
	const auto snapshot = root_snapshot();
	const auto root_actions = texas::MultiwayPublicBuilder::make_legal_actions(
		snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, root_actions);

	const auto child_snapshot = texas::MultiwayState::from_snapshot(root.betting)
									.apply(root_actions[1].action, root_actions[1].target_street_contribution)
									.snapshot();
	const auto child_actions = texas::MultiwayPublicBuilder::make_legal_actions(
		child_snapshot, { 0, 0, 500, 0 });
	const auto child = texas::MultiwayPublicBuilder::make_action_child(root, 1, child_actions);
	const auto fixed_child = texas::MultiwayPublicBuilder::make_action_child(
		root, 1, child_snapshot, child_actions);

	EXPECT_EQ(child.parent_id, root.id);
	EXPECT_EQ(child.history.size(), 1U);
	EXPECT_EQ(child.history[0].actor, 0);
	EXPECT_EQ(child.betting.current_bet, 250);
	EXPECT_TRUE(child.id != root.id);
	EXPECT_TRUE(child.canonical_history_id != root.canonical_history_id);
	EXPECT_EQ(fixed_child.id, child.id);
	EXPECT_EQ(fixed_child.betting.current_bet, child.betting.current_bet);
}

TEST_CASE(multiway_public_builder_schema_v2_canonicalizes_menu_and_root_identity)
{
	const auto snapshot = root_snapshot();
	const std::vector<texas::MultiwayActionDescriptor> first_input = {
		{ texas::MultiwayAction::AllIn, 13U, 1'000, 91U },
		{ texas::MultiwayAction::Bet, 11U, 250, 92U },
		{ texas::MultiwayAction::Check, 12U, 0, 93U },
		{ texas::MultiwayAction::Bet, 14U, 250, 94U },
	};
	const std::vector<texas::MultiwayActionDescriptor> second_input = {
		{ texas::MultiwayAction::Check, 0U, 0, 0U },
		{ texas::MultiwayAction::Bet, 1U, 250, 0U },
		{ texas::MultiwayAction::AllIn, 2U, 1'000, 0U },
	};

	const auto first_menu = texas::MultiwayPublicBuilder::canonicalize_action_menu(snapshot, first_input);
	const auto second_menu = texas::MultiwayPublicBuilder::canonicalize_action_menu(snapshot, second_input);
	EXPECT_EQ(first_menu, second_menu);
	EXPECT_TRUE(first_menu.front().action_menu_id != 0U);
	for (std::size_t index = 0U; index < first_menu.size(); ++index)
	{
		EXPECT_EQ(first_menu[index].action_index, static_cast<std::uint32_t>(index));
		EXPECT_EQ(first_menu[index].action_menu_id, first_menu.front().action_menu_id);
	}

	auto changed_input = second_input;
	changed_input[1].target_street_contribution = 300;
	const auto changed_menu = texas::MultiwayPublicBuilder::canonicalize_action_menu(snapshot, changed_input);
	EXPECT_TRUE(changed_menu.front().action_menu_id != first_menu.front().action_menu_id);

	const std::vector<std::uint8_t> first_board = {
		texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U)
	};
	const std::vector<std::uint8_t> permuted_board = {
		texas::card_to_int(9U, 2U), texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U)
	};
	const auto first_root = texas::MultiwayPublicBuilder::make_root(snapshot, first_board, first_menu);
	const auto second_root = texas::MultiwayPublicBuilder::make_root(snapshot, permuted_board, second_menu);
	EXPECT_EQ(first_root.board, second_root.board);
	EXPECT_EQ(first_root.canonical_history_id, second_root.canonical_history_id);
	EXPECT_EQ(first_root.id, second_root.id);
}

TEST_CASE(multiway_public_builder_schema_v2_changes_menu_id_for_off_tree_action)
{
	const auto snapshot = root_snapshot();
	const texas::MultiwayActionAbstraction abstraction;
	const auto menu = abstraction.make_legal_actions(snapshot);
	const auto expanded = texas::MultiwayActionAbstraction::insert_exact_observed_action(
		snapshot, menu, texas::MultiwayAction::Bet, 501);

	EXPECT_TRUE(menu.front().action_menu_id != expanded.front().action_menu_id);
	EXPECT_TRUE(std::any_of(expanded.begin(), expanded.end(), [](const auto& action) {
		return action.action == texas::MultiwayAction::Bet && action.target_street_contribution == 501;
	}));
	const auto expanded_root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { 2U, 7U, 9U }, expanded);
	expect_view_identity_matches(expanded_root);
}

TEST_CASE(multiway_public_builder_schema_v2_identity_inspector_matches_reference_hashes)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, menu);
	const auto root_inspection = texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, root.history, root.legal_actions);

	EXPECT_TRUE(root_inspection.history_valid);
	EXPECT_EQ(root_inspection.canonical_history_id, texas::MultiwayPublicBuilder::stable_history_id(root.history));
	EXPECT_EQ(root_inspection.public_state_id.value, texas::MultiwayPublicBuilder::stable_public_state_id(root.betting, root.board, root.history, root.legal_actions));

	auto action_child = root;
	action_child.history.push_back({ 0, menu[1] });
	action_child.history.back().action.action_index = 0U;
	const auto child_inspection = texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		action_child.betting, action_child.board, action_child.history, action_child.legal_actions);
	EXPECT_TRUE(child_inspection.history_valid);
	EXPECT_EQ(child_inspection.canonical_history_id, texas::MultiwayPublicBuilder::stable_history_id(action_child.history));
	EXPECT_EQ(child_inspection.public_state_id.value, texas::MultiwayPublicBuilder::stable_public_state_id(action_child.betting, action_child.board, action_child.history, action_child.legal_actions));

	const std::vector<texas::MultiwayActionDescriptor> empty_menu;
	const auto empty_menu_inspection = texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, root.history, empty_menu);
	EXPECT_TRUE(empty_menu_inspection.history_valid);
	EXPECT_EQ(empty_menu_inspection.public_state_id.value, texas::MultiwayPublicBuilder::stable_public_state_id(root.betting, root.board, root.history, empty_menu));
}

TEST_CASE(multiway_public_builder_schema_v2_identity_inspector_rejects_malformed_history)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, menu);
	auto valid_history = std::vector<texas::MultiwayPublicHistoryEntry>{ { 0, menu[1] } };
	valid_history.front().action.action_index = 0U;

	const auto expect_invalid = [&](auto mutate) {
		auto history = valid_history;
		mutate(history.front());
		const auto inspection = texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
			root.betting, root.board, history, root.legal_actions);
		EXPECT_TRUE(!inspection.history_valid);
		auto view = texas::MultiwayPublicBuilder::view_of(root);
		view.history = history.data();
		view.history_count = history.size();
		auto view_inspection = inspection;
		view_inspection.canonical_history_id = 99U;
		view_inspection.public_state_id.value = 99U;
		view_inspection.history_valid = true;
		EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(view, view_inspection));
		EXPECT_EQ(view_inspection.canonical_history_id, 0U);
		EXPECT_EQ(view_inspection.public_state_id.value, 0U);
		EXPECT_TRUE(!view_inspection.history_valid);
	};

	expect_invalid([](auto& value) { value.actor = -1; });
	expect_invalid([](auto& value) { value.actor = 3; });
	expect_invalid([](auto& value) { value.action.action = static_cast<texas::MultiwayAction>(255U); });
	expect_invalid([](auto& value) { value.action.action_index = 1U; });
	expect_invalid([](auto& value) { value.action.action_menu_id = 0U; });
	expect_invalid([](auto& value) { value.action.target_street_contribution = -1; });

	auto boundary_history = valid_history;
	boundary_history.front().actor = 2;
	boundary_history.front().action.target_street_contribution = 0;
	texas::MultiwayPublicIdentityInspection boundary_identity;
	EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, boundary_history, root.legal_actions, boundary_identity));
	EXPECT_TRUE(boundary_identity.history_valid);
	auto boundary_view = texas::MultiwayPublicBuilder::view_of(root);
	boundary_view.history = boundary_history.data();
	boundary_view.history_count = boundary_history.size();
	texas::MultiwayPublicIdentityInspection boundary_view_identity;
	EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		boundary_view, boundary_view_identity));
	EXPECT_EQ(boundary_view_identity.canonical_history_id, boundary_identity.canonical_history_id);
	EXPECT_EQ(boundary_view_identity.public_state_id, boundary_identity.public_state_id);
}

TEST_CASE(multiway_public_builder_schema_v2_identity_inspector_out_parameter_is_transactional)
{
	const auto snapshot = root_snapshot();
	const auto menu = texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 250, 0 });
	const auto root = texas::MultiwayPublicBuilder::make_root(
		snapshot, { texas::card_to_int(2U, 0U), texas::card_to_int(7U, 1U), texas::card_to_int(9U, 2U) }, menu);
	auto history = std::vector<texas::MultiwayPublicHistoryEntry>{ { 0, menu[1] } };
	history.front().action.action_index = 0U;

	texas::MultiwayPublicIdentityInspection identity;
	EXPECT_TRUE(texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, history, root.legal_actions, identity));
	EXPECT_TRUE(identity.history_valid);
	EXPECT_EQ(identity.canonical_history_id, texas::MultiwayPublicBuilder::stable_history_id(history));
	EXPECT_EQ(identity.public_state_id.value, texas::MultiwayPublicBuilder::stable_public_state_id(root.betting, root.board, history, root.legal_actions));

	history.front().actor = -1;
	EXPECT_TRUE(!texas::MultiwayPublicBuilder::inspect_schema_v2_identity(
		root.betting, root.board, history, root.legal_actions, identity));
	EXPECT_EQ(identity.canonical_history_id, 0U);
	EXPECT_EQ(identity.public_state_id.value, 0U);
	EXPECT_TRUE(!identity.history_valid);
}

TEST_CASE(multiway_public_builder_lossless_current_round_key_tracks_exact_targets)
{
	const auto snapshot = root_snapshot();
	const texas::MultiwayActionAbstraction abstraction;
	const auto menu = abstraction.make_legal_actions(snapshot);
	const auto root = texas::MultiwayPublicBuilder::make_root(snapshot, { 8U, 13U, 18U }, menu);
	const auto expanded = texas::MultiwayActionAbstraction::insert_exact_observed_action(
		snapshot, menu, texas::MultiwayAction::Bet, 501);
	const auto expanded_root = texas::MultiwayPublicBuilder::make_root(snapshot, { 8U, 13U, 18U }, expanded);

	EXPECT_TRUE(root.id != expanded_root.id);
	EXPECT_EQ(
		expanded_root.id.value,
		texas::MultiwayPublicBuilder::stable_lossless_current_round_key(
			expanded_root.betting, expanded_root.board, expanded_root.history, expanded_root.legal_actions));
}

TEST_CASE(multiway_public_builder_rejects_mismatched_action_targets)
{
	const auto snapshot = root_snapshot();
	EXPECT_THROW(
		texas::MultiwayPublicBuilder::make_legal_actions(snapshot, { 0, 0 }),
		std::invalid_argument);
}
