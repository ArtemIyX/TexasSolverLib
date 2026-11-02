#include "solver/multiway/engine/multiway_traversal.hpp"
#include "solver/multiway/engine/multiway_memory.hpp"
#include "util/tracy.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <limits>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace texas::solver::multiway
{
	namespace
	{
#pragma pack(push, 8)
		struct DiscoveryMergeDiagnosticsDelta
		{
			std::uint64_t public_state_merge_nanoseconds = 0U;
			std::uint64_t row_merge_nanoseconds = 0U;
			std::uint64_t public_state_source_elements = 0U;
			std::uint64_t row_source_elements = 0U;
			std::uint64_t public_descriptor_copy_count = 0U;
			std::uint64_t public_descriptor_copy_bytes = 0U;
			std::uint64_t nested_descriptor_copy_count = 0U;
			std::uint64_t nested_descriptor_copy_bytes = 0U;
			std::uint64_t output_capacity_reuse_events = 0U;
			std::uint64_t output_capacity_reuse_bytes = 0U;
			std::uint64_t public_state_duplicate_candidates = 0U;
			std::uint64_t row_duplicate_candidates = 0U;
		};
#pragma pack(pop)

		[[nodiscard]] bool action_descriptor_less(
			const MultiwayActionDescriptor& left,
			const MultiwayActionDescriptor& right) noexcept
		{
			if (left.action != right.action)
				return static_cast<std::uint8_t>(left.action) < static_cast<std::uint8_t>(right.action);
			if (left.action_index != right.action_index)
				return left.action_index < right.action_index;
			if (left.target_street_contribution != right.target_street_contribution)
				return left.target_street_contribution < right.target_street_contribution;
			return left.action_menu_id < right.action_menu_id;
		}

		[[nodiscard]] bool discovery_betting_equal(
			const MultiwayDiscoveryBettingSnapshot& left,
			const MultiwayDiscoveryBettingSnapshot& right) noexcept
		{
			if (left.stacks_count != right.stacks_count ||
				left.contributions_count != right.contributions_count ||
				left.street_contributions_count != right.street_contributions_count ||
				left.folded_count != right.folded_count || left.all_in_count != right.all_in_count ||
				left.may_raise_count != right.may_raise_count || left.pending_count != right.pending_count ||
				left.has_acted_count != right.has_acted_count ||
				left.bet_faced_when_acted_count != right.bet_faced_when_acted_count ||
				left.current_player != right.current_player ||
				left.last_aggressor != right.last_aggressor || left.current_bet != right.current_bet ||
				left.last_full_raise_size != right.last_full_raise_size || left.big_blind != right.big_blind ||
				left.street != right.street ||
				left.stacks_count > kMultiwayFixedMaxSeats ||
				left.contributions_count > kMultiwayFixedMaxSeats ||
				left.street_contributions_count > kMultiwayFixedMaxSeats ||
				left.folded_count > kMultiwayFixedMaxSeats || left.all_in_count > kMultiwayFixedMaxSeats ||
				left.may_raise_count > kMultiwayFixedMaxSeats || left.pending_count > kMultiwayFixedMaxSeats ||
				left.has_acted_count > kMultiwayFixedMaxSeats ||
				left.bet_faced_when_acted_count > kMultiwayFixedMaxSeats)
				return false;
			const auto equal_prefix = [](const auto& left_values, const auto& right_values, std::size_t count) {
				return std::equal(left_values.begin(), left_values.begin() + count, right_values.begin());
			};
			if (!equal_prefix(left.stacks, right.stacks, left.stacks_count) ||
				!equal_prefix(left.contributions, right.contributions, left.contributions_count) ||
				!equal_prefix(left.street_contributions, right.street_contributions, left.street_contributions_count) ||
				!equal_prefix(left.folded, right.folded, left.folded_count) ||
				!equal_prefix(left.all_in, right.all_in, left.all_in_count) ||
				!equal_prefix(left.may_raise, right.may_raise, left.may_raise_count) ||
				!equal_prefix(left.pending, right.pending, left.pending_count) ||
				!equal_prefix(left.has_acted, right.has_acted, left.has_acted_count) ||
				!equal_prefix(left.bet_faced_when_acted, right.bet_faced_when_acted, left.bet_faced_when_acted_count))
				return false;
			return true;
		}

		template <typename SourceT, typename DestinationT, std::size_t Capacity>
		void copy_bounded_values(
			const std::vector<SourceT>& source,
			std::array<DestinationT, Capacity>& destination,
			std::uint8_t& destination_count)
		{
			if (source.size() > Capacity)
				throw std::length_error("multiway discovery betting field exceeds fixed capacity");
			destination_count = static_cast<std::uint8_t>(source.size());
			for (std::size_t index = 0U; index < source.size(); ++index)
				destination[index] = static_cast<DestinationT>(source[index]);
		}

		template <typename T>
		[[nodiscard]] bool pointer_starts_in_vector(
			const std::vector<T>& values,
			const T* pointer) noexcept
		{
			if (pointer == nullptr || values.empty())
				return false;
			const std::less<const T*> less;
			const auto* begin = values.data();
			const auto* end = begin + values.size();
			return !less(pointer, begin) && less(pointer, end);
		}

		void copy_discovery_betting(
			const MultiwayPublicStateView& view,
			MultiwayDiscoveryBettingSnapshot& destination)
		{
			if (view.betting != nullptr)
			{
				const auto& source = *view.betting;
				copy_bounded_values(source.stacks, destination.stacks, destination.stacks_count);
				copy_bounded_values(source.contributions, destination.contributions, destination.contributions_count);
				copy_bounded_values(source.street_contributions, destination.street_contributions, destination.street_contributions_count);
				copy_bounded_values(source.folded, destination.folded, destination.folded_count);
				copy_bounded_values(source.all_in, destination.all_in, destination.all_in_count);
				copy_bounded_values(source.may_raise, destination.may_raise, destination.may_raise_count);
				copy_bounded_values(source.pending, destination.pending, destination.pending_count);
				copy_bounded_values(source.has_acted, destination.has_acted, destination.has_acted_count);
				copy_bounded_values(source.bet_faced_when_acted, destination.bet_faced_when_acted, destination.bet_faced_when_acted_count);
				destination.current_player = source.current_player;
				destination.last_aggressor = source.last_aggressor;
				destination.current_bet = source.current_bet;
				destination.last_full_raise_size = source.last_full_raise_size;
				destination.big_blind = source.big_blind;
				destination.street = source.street;
				return;
			}

			const auto& source = *view.fixed_betting;
			if (source.seat_count > kMultiwayFixedMaxSeats)
				throw std::length_error("multiway discovery fixed betting state exceeds seat capacity");
			destination.stacks_count = source.seat_count;
			destination.contributions_count = source.seat_count;
			destination.street_contributions_count = source.seat_count;
			destination.folded_count = source.seat_count;
			destination.all_in_count = source.seat_count;
			destination.may_raise_count = source.seat_count;
			destination.pending_count = source.seat_count;
			destination.has_acted_count = source.seat_count;
			destination.bet_faced_when_acted_count = source.seat_count;
			for (std::size_t seat = 0U; seat < source.seat_count; ++seat)
			{
				destination.stacks[seat] = source.stacks[seat];
				destination.contributions[seat] = source.contributions[seat];
				destination.street_contributions[seat] = source.street_contributions[seat];
				destination.folded[seat] = static_cast<std::uint8_t>(source.folded[seat]);
				destination.all_in[seat] = static_cast<std::uint8_t>(source.all_in[seat]);
				destination.may_raise[seat] = static_cast<std::uint8_t>(source.may_raise[seat]);
				destination.pending[seat] = static_cast<std::uint8_t>(source.pending[seat]);
				destination.has_acted[seat] = static_cast<std::uint8_t>(source.has_acted[seat]);
				destination.bet_faced_when_acted[seat] = source.bet_faced_when_acted[seat];
			}
			destination.current_player = source.current_player;
			destination.last_aggressor = source.last_aggressor;
			destination.current_bet = source.current_bet;
			destination.last_full_raise_size = source.last_full_raise_size;
			destination.big_blind = source.big_blind;
			destination.street = source.street;
		}

		[[nodiscard]] bool record_history_equal(
			const MultiwayDiscoveryStream& left_stream,
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryStream& right_stream,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			if (left.history_count != right.history_count ||
				left.history_offset > left_stream.history_arena().size() ||
				right.history_offset > right_stream.history_arena().size() ||
				left.history_count > left_stream.history_arena().size() - left.history_offset ||
				right.history_count > right_stream.history_arena().size() - right.history_offset)
				return false;
			for (std::size_t index = 0U; index < left.history_count; ++index)
			{
				if (!(left_stream.history_arena()[left.history_offset + index] ==
					right_stream.history_arena()[right.history_offset + index]))
					return false;
			}
			return true;
		}

		[[nodiscard]] bool record_payload_equal(
			const MultiwayDiscoveryStream& left_stream,
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryStream& right_stream,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			if (left.id != right.id ||
				left.canonical_history_id != right.canonical_history_id ||
				!discovery_betting_equal(left.betting, right.betting) ||
				left.board_count != right.board_count ||
				left.board_count > left.board.size() ||
				left.board_runout != right.board_runout ||
				left.legal_action_count != right.legal_action_count ||
				left.legal_action_offset > left_stream.menu_arena().size() ||
				right.legal_action_offset > right_stream.menu_arena().size() ||
				left.legal_action_count > left_stream.menu_arena().size() - left.legal_action_offset ||
				right.legal_action_count > right_stream.menu_arena().size() - right.legal_action_offset ||
				!record_history_equal(left_stream, left, right_stream, right))
				return false;
			for (std::size_t index = 0U; index < left.board_count; ++index)
				if (left.board[index] != right.board[index])
					return false;
			for (std::size_t index = 0U; index < left.legal_action_count; ++index)
				if (left_stream.menu_arena()[left.legal_action_offset + index] !=
					right_stream.menu_arena()[right.legal_action_offset + index])
					return false;
			return true;
		}

		[[nodiscard]] bool record_edge_equal(
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			if (left.incoming_kind != right.incoming_kind || left.incoming_action != right.incoming_action ||
				left.dealt_card != right.dealt_card || left.dealt_card_count != right.dealt_card_count ||
				left.transition_board_count != right.transition_board_count ||
				left.dealt_card_count > left.dealt_cards.size() ||
				left.transition_board_count > left.transition_board.size())
				return false;
			for (std::size_t index = 0U; index < left.dealt_card_count; ++index)
				if (left.dealt_cards[index] != right.dealt_cards[index])
					return false;
			for (std::size_t index = 0U; index < left.transition_board_count; ++index)
				if (left.transition_board[index] != right.transition_board[index])
					return false;
			return true;
		}

		[[nodiscard]] bool record_exact_equal(
			const MultiwayDiscoveryStream& left_stream,
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryStream& right_stream,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			return left.parent_id == right.parent_id &&
				record_edge_equal(left, right) &&
				record_payload_equal(left_stream, left, right_stream, right);
		}

		[[nodiscard]] bool record_compatible(
			const MultiwayDiscoveryStream& left_stream,
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryStream& right_stream,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			if (record_exact_equal(left_stream, left, right_stream, right))
				return true;
			const auto chance_or_transition = [](MultiwayPublicParentEdgeKind kind) {
				return kind == MultiwayPublicParentEdgeKind::BoardChance ||
					kind == MultiwayPublicParentEdgeKind::StreetTransition;
			};
			return record_payload_equal(left_stream, left, right_stream, right) &&
				chance_or_transition(left.incoming_kind) &&
				chance_or_transition(right.incoming_kind);
		}

		[[nodiscard]] bool discovery_record_less(
			const MultiwayDiscoveryRecord& left,
			const MultiwayDiscoveryRecord& right) noexcept
		{
			const auto& lhs = left;
			const auto& rhs = right;
			if (lhs.id != rhs.id)
				return lhs.id < rhs.id;
			if (lhs.parent_id != rhs.parent_id)
				return lhs.parent_id < rhs.parent_id;
			if (lhs.incoming_kind != rhs.incoming_kind)
				return static_cast<std::uint8_t>(lhs.incoming_kind) < static_cast<std::uint8_t>(rhs.incoming_kind);
			if (action_descriptor_less(lhs.incoming_action, rhs.incoming_action))
				return true;
			if (action_descriptor_less(rhs.incoming_action, lhs.incoming_action))
				return false;
			if (lhs.dealt_card != rhs.dealt_card)
				return lhs.dealt_card < rhs.dealt_card;
			const auto dealt_cards_less = std::lexicographical_compare(
				lhs.dealt_cards.begin(), lhs.dealt_cards.begin() + lhs.dealt_card_count,
				rhs.dealt_cards.begin(), rhs.dealt_cards.begin() + rhs.dealt_card_count);
			const auto dealt_cards_greater = std::lexicographical_compare(
				rhs.dealt_cards.begin(), rhs.dealt_cards.begin() + rhs.dealt_card_count,
				lhs.dealt_cards.begin(), lhs.dealt_cards.begin() + lhs.dealt_card_count);
			if (dealt_cards_less || dealt_cards_greater)
				return dealt_cards_less;
			if (lhs.dealt_card_count != rhs.dealt_card_count)
				return lhs.dealt_card_count < rhs.dealt_card_count;
			const auto transition_board_less = std::lexicographical_compare(
				lhs.transition_board.begin(), lhs.transition_board.begin() + lhs.transition_board_count,
				rhs.transition_board.begin(), rhs.transition_board.begin() + rhs.transition_board_count);
			const auto transition_board_greater = std::lexicographical_compare(
				rhs.transition_board.begin(), rhs.transition_board.begin() + rhs.transition_board_count,
				lhs.transition_board.begin(), lhs.transition_board.begin() + lhs.transition_board_count);
			if (transition_board_less || transition_board_greater)
				return transition_board_less;
			if (lhs.transition_board_count != rhs.transition_board_count)
				return lhs.transition_board_count < rhs.transition_board_count;
			return false;
		}

		[[nodiscard]] bool row_shape_less(
			const MultiwaySparseRowShape& left,
			const MultiwaySparseRowShape& right) noexcept
		{
			if (left.infoset != right.infoset)
				return left.infoset < right.infoset;
			if (left.bucket_count != right.bucket_count)
				return left.bucket_count < right.bucket_count;
			return left.action_count < right.action_count;
		}

		void record_discovery_descriptor_copy(
			const MultiwayPublicStateDescriptor& state,
			DiscoveryMergeDiagnosticsDelta& diagnostics) noexcept
		{
			++diagnostics.public_descriptor_copy_count;
			diagnostics.public_descriptor_copy_bytes += sizeof(MultiwayPublicStateDescriptor);
			const auto record = [&diagnostics](std::size_t count, std::size_t bytes) {
				diagnostics.nested_descriptor_copy_count += static_cast<std::uint64_t>(count);
				diagnostics.nested_descriptor_copy_bytes += static_cast<std::uint64_t>(count * bytes);
			};
			record(state.board.size(), sizeof(std::uint8_t));
			record(state.incoming_edge.dealt_cards.size(), sizeof(std::uint8_t));
			record(state.incoming_edge.transition_board.size(), sizeof(std::uint8_t));
			record(state.betting.stacks.size(), sizeof(int));
			record(state.betting.contributions.size(), sizeof(int));
			record(state.betting.street_contributions.size(), sizeof(int));
			record(state.betting.folded.size(), sizeof(std::uint8_t));
			record(state.betting.all_in.size(), sizeof(std::uint8_t));
			record(state.betting.may_raise.size(), sizeof(std::uint8_t));
			record(state.betting.pending.size(), sizeof(std::uint8_t));
			record(state.betting.has_acted.size(), sizeof(std::uint8_t));
			record(state.betting.bet_faced_when_acted.size(), sizeof(int));
			record(state.history.size(), sizeof(MultiwayPublicHistoryEntry));
			record(state.legal_actions.size(), sizeof(MultiwayActionDescriptor));
		}

		void merge_public_state_streams_reference(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& output,
			std::vector<std::size_t>& cursors,
			DiscoveryMergeDiagnosticsDelta& diagnostics)
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states");
			const auto merge_started = std::chrono::steady_clock::now();
			if (streams.size() == 1U)
			{
				const auto& stream = *streams.front();
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.single_stream");
				{
					TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.single_stream.capacity");
					if (output.capacity() >= stream.public_state_count())
					{
						++diagnostics.output_capacity_reuse_events;
						diagnostics.output_capacity_reuse_bytes += static_cast<std::uint64_t>(stream.public_state_count() * sizeof(MultiwayPublicStateDescriptor));
					}
				}
				{
					TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.single_stream.telemetry");
					output.clear();
					output.reserve(stream.public_state_count());
					for (std::size_t index = 0U; index < stream.public_state_count(); ++index)
					{
						output.push_back(stream.materialize_public_state(index));
						record_discovery_descriptor_copy(output.back(), diagnostics);
					}
				}
				{
					TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.single_stream.cursor");
					cursors.assign(1U, stream.public_state_count());
				}
				diagnostics.public_state_merge_nanoseconds = static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - merge_started)
						.count());
				diagnostics.public_state_source_elements = static_cast<std::uint64_t>(stream.public_state_count());
				diagnostics.public_state_duplicate_candidates = 0U;
				return;
			}
			output.clear();
			std::size_t total = 0U;
			for (const auto* stream : streams)
				total += stream->public_state_count();
			{
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.prepare_output");
				if (output.capacity() >= total)
				{
					++diagnostics.output_capacity_reuse_events;
					diagnostics.output_capacity_reuse_bytes += static_cast<std::uint64_t>(total * sizeof(MultiwayPublicStateDescriptor));
				}
				output.reserve(total);
			}
			cursors.assign(streams.size(), 0U);
			{
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.multi_stream");
				while (true)
				{
					std::size_t first_stream = streams.size();
					for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
					{
						if (cursors[stream_index] == streams[stream_index]->public_state_count())
							continue;
						if (first_stream == streams.size() ||
							streams[stream_index]->public_state_records()[cursors[stream_index]].id <
								streams[first_stream]->public_state_records()[cursors[first_stream]].id)
							first_stream = stream_index;
					}
					if (first_stream == streams.size())
						break;
					const auto id = streams[first_stream]->public_state_records()[cursors[first_stream]].id;
					std::size_t selected_stream = first_stream;
					std::size_t selected_index = cursors[first_stream];
					for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
					{
						const auto& stream = *streams[stream_index];
						if (cursors[stream_index] == stream.public_state_count())
							continue;
						const auto& candidate = stream.public_state_records()[cursors[stream_index]];
						if (candidate.id != id)
							continue;
						const auto& selected = streams[selected_stream]->public_state_records()[selected_index];
						if (!record_compatible(*streams[selected_stream], selected, stream, candidate))
							throw std::invalid_argument("multiway discovery merge found conflicting public-state descriptors");
						if (discovery_record_less(candidate, selected))
						{
							selected_stream = stream_index;
							selected_index = cursors[stream_index];
						}
						++cursors[stream_index];
					}
					auto& selected = *streams[selected_stream];
					output.push_back(selected.materialize_public_state(selected_index));
					record_discovery_descriptor_copy(output.back(), diagnostics);
				}
			}
			diagnostics.public_state_merge_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - merge_started)
					.count());
			diagnostics.public_state_source_elements = static_cast<std::uint64_t>(total);
			diagnostics.public_state_duplicate_candidates = static_cast<std::uint64_t>(total - output.size());
		}

		void merge_row_streams_reference(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwaySparseRowShape>& output,
			std::vector<std::size_t>& cursors,
			DiscoveryMergeDiagnosticsDelta& diagnostics)
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows");
			const auto merge_started = std::chrono::steady_clock::now();
			if (streams.size() == 1U)
			{
				const auto& stream = *streams.front();
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.single_stream");
				{
					TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.single_stream.copy");
					output.assign(stream.rows().begin(), stream.rows().end());
				}
				{
					TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.single_stream.cursor");
					cursors.assign(1U, stream.row_count());
				}
				diagnostics.row_merge_nanoseconds = static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::steady_clock::now() - merge_started)
						.count());
				diagnostics.row_source_elements = static_cast<std::uint64_t>(stream.row_count());
				diagnostics.row_duplicate_candidates = 0U;
				return;
			}
			output.clear();
			std::size_t total = 0U;
			for (const auto* stream : streams)
				total += stream->row_count();
			{
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.prepare_output");
				output.reserve(total);
			}
			cursors.assign(streams.size(), 0U);
			{
				TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.multi_stream");
				while (true)
				{
					std::size_t first_stream = streams.size();
					for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
					{
						if (cursors[stream_index] == streams[stream_index]->row_count())
							continue;
						if (first_stream == streams.size() || streams[stream_index]->rows()[cursors[stream_index]].infoset < streams[first_stream]->rows()[cursors[first_stream]].infoset)
							first_stream = stream_index;
					}
					if (first_stream == streams.size())
						break;
					const auto infoset = streams[first_stream]->rows()[cursors[first_stream]].infoset;
					output.push_back(streams[first_stream]->rows()[cursors[first_stream]]);
					for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
					{
						const auto& stream = *streams[stream_index];
						if (cursors[stream_index] == stream.row_count() || stream.rows()[cursors[stream_index]].infoset != infoset)
							continue;
						const auto& candidate = stream.rows()[cursors[stream_index]];
						if (candidate.bucket_count != output.back().bucket_count || candidate.action_count != output.back().action_count)
							throw std::invalid_argument("multiway discovery merge found conflicting row shapes");
						++cursors[stream_index];
					}
				}
			}
			diagnostics.row_merge_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - merge_started)
					.count());
			diagnostics.row_source_elements = static_cast<std::uint64_t>(total);
			diagnostics.row_duplicate_candidates = static_cast<std::uint64_t>(total - output.size());
		}

		template <typename StreamKeyLess>
		void tournament_push(
			std::vector<std::size_t>& tournament,
			std::size_t& active_count,
			std::size_t stream_index,
			StreamKeyLess less)
		{
			tournament[active_count] = stream_index;
			std::size_t current = active_count;
			++active_count;
			while (current != 0U)
			{
				const auto parent = (current - 1U) / 2U;
				if (!less(tournament[current], tournament[parent]))
					break;
				std::swap(tournament[current], tournament[parent]);
				current = parent;
			}
		}

		template <typename StreamKeyLess>
		void tournament_advance(
			std::vector<std::size_t>& tournament,
			std::size_t& active_count,
			bool exhausted,
			StreamKeyLess less)
		{
			if (exhausted)
			{
				--active_count;
				if (active_count == 0U)
					return;
				tournament[0U] = tournament[active_count];
			}
			std::size_t current = 0U;
			while (true)
			{
				const auto left = current * 2U + 1U;
				if (left >= active_count)
					break;
				const auto right = left + 1U;
				const auto child = right < active_count && less(tournament[right], tournament[left])
					? right
					: left;
				if (!less(tournament[child], tournament[current]))
					break;
				std::swap(tournament[current], tournament[child]);
				current = child;
			}
		}

		void merge_public_state_streams_tournament(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& output,
			std::vector<std::size_t>& cursors,
			std::vector<std::size_t>& tournament,
			DiscoveryMergeDiagnosticsDelta& diagnostics)
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.public_states.tournament");
			if (streams.size() <= 1U)
			{
				merge_public_state_streams_reference(streams, output, cursors, diagnostics);
				return;
			}
			const auto merge_started = std::chrono::steady_clock::now();
			output.clear();
			std::size_t total = 0U;
			for (const auto* stream : streams)
				total += stream->public_state_count();
			if (output.capacity() >= total)
			{
				++diagnostics.output_capacity_reuse_events;
				diagnostics.output_capacity_reuse_bytes += static_cast<std::uint64_t>(total * sizeof(MultiwayPublicStateDescriptor));
			}
			output.reserve(total);
			cursors.resize(streams.size());
			std::fill(cursors.begin(), cursors.end(), 0U);
			std::size_t active_count = 0U;
			const auto less = [&streams, &cursors](std::size_t left, std::size_t right) {
				const auto& left_stream = *streams[left];
				const auto& right_stream = *streams[right];
					const auto& left_state = left_stream.public_state_records()[cursors[left]];
					const auto& right_state = right_stream.public_state_records()[cursors[right]];
				return left_state.id != right_state.id ? left_state.id < right_state.id : left < right;
			};
			for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
			{
				if (streams[stream_index]->public_state_count() != 0U)
					tournament_push(tournament, active_count, stream_index, less);
			}
			while (active_count != 0U)
			{
				const auto id = streams[tournament[0U]]->public_state_records()[cursors[tournament[0U]]].id;
				std::size_t selected_stream = tournament[0U];
				std::size_t selected_index = cursors[selected_stream];
				while (active_count != 0U)
				{
					const auto stream_index = tournament[0U];
					const auto& stream = *streams[stream_index];
					const auto candidate_index = cursors[stream_index];
					const auto& candidate = stream.public_state_records()[candidate_index];
					if (candidate.id != id)
						break;
					const auto& selected = streams[selected_stream]->public_state_records()[selected_index];
					if (!record_compatible(*streams[selected_stream], selected, stream, candidate))
						throw std::invalid_argument("multiway discovery merge found conflicting public-state descriptors");
					if (discovery_record_less(candidate, selected))
					{
						selected_stream = stream_index;
						selected_index = candidate_index;
					}
					++cursors[stream_index];
					tournament_advance(
						tournament, active_count,
						cursors[stream_index] == stream.public_state_count(), less);
				}
				auto& selected = *streams[selected_stream];
				output.push_back(selected.materialize_public_state(selected_index));
				record_discovery_descriptor_copy(output.back(), diagnostics);
			}
			diagnostics.public_state_merge_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - merge_started)
					.count());
			diagnostics.public_state_source_elements = static_cast<std::uint64_t>(total);
			diagnostics.public_state_duplicate_candidates = static_cast<std::uint64_t>(total - output.size());
		}

		void merge_row_streams_tournament(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwaySparseRowShape>& output,
			std::vector<std::size_t>& cursors,
			std::vector<std::size_t>& tournament,
			DiscoveryMergeDiagnosticsDelta& diagnostics)
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.discovery_merge.rows.tournament");
			if (streams.size() <= 1U)
			{
				merge_row_streams_reference(streams, output, cursors, diagnostics);
				return;
			}
			const auto merge_started = std::chrono::steady_clock::now();
			output.clear();
			std::size_t total = 0U;
			for (const auto* stream : streams)
				total += stream->row_count();
			output.reserve(total);
			cursors.resize(streams.size());
			std::fill(cursors.begin(), cursors.end(), 0U);
			std::size_t active_count = 0U;
			const auto less = [&streams, &cursors](std::size_t left, std::size_t right) {
				const auto& left_stream = *streams[left];
				const auto& right_stream = *streams[right];
				const auto& left_row = left_stream.rows()[cursors[left]];
				const auto& right_row = right_stream.rows()[cursors[right]];
				return left_row.infoset != right_row.infoset ? left_row.infoset < right_row.infoset : left < right;
			};
			for (std::size_t stream_index = 0U; stream_index < streams.size(); ++stream_index)
			{
				if (streams[stream_index]->row_count() != 0U)
					tournament_push(tournament, active_count, stream_index, less);
			}
			while (active_count != 0U)
			{
				const auto infoset = streams[tournament[0U]]->rows()[cursors[tournament[0U]]].infoset;
				const auto first_stream = tournament[0U];
				output.push_back(streams[first_stream]->rows()[cursors[first_stream]]);
				bool first_candidate_in_group = true;
				while (active_count != 0U)
				{
					const auto stream_index = tournament[0U];
					const auto& stream = *streams[stream_index];
					if (stream.rows()[cursors[stream_index]].infoset != infoset)
						break;
					const auto& candidate = stream.rows()[cursors[stream_index]];
					if (!first_candidate_in_group && (candidate.bucket_count != output.back().bucket_count || candidate.action_count != output.back().action_count))
						throw std::invalid_argument("multiway discovery merge found conflicting row shapes");
					first_candidate_in_group = false;
					++cursors[stream_index];
					tournament_advance(
						tournament, active_count,
						cursors[stream_index] == stream.row_count(), less);
				}
			}
			diagnostics.row_merge_nanoseconds = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - merge_started)
					.count());
			diagnostics.row_source_elements = static_cast<std::uint64_t>(total);
			diagnostics.row_duplicate_candidates = static_cast<std::uint64_t>(total - output.size());
		}

		void build_parent_first_order(
			const std::vector<MultiwayPublicStateDescriptor>& candidates,
			const MultiwaySolverCoordinator& coordinator,
			MultiwayAdmissionDiagnostics& diagnostics,
			std::vector<std::size_t>& order,
			std::vector<std::size_t>& parent_indexes,
			std::vector<std::uint32_t>& depths,
			std::vector<std::uint8_t>& colors,
			std::vector<std::size_t>& stack)
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.coordinator.parent_order.build");
			order.resize(candidates.size());
			parent_indexes.assign(candidates.size(), candidates.size());
			depths.assign(candidates.size(), 0U);
			colors.assign(candidates.size(), 0U);
			stack.clear();
			if (!candidates.empty())
				++diagnostics.parent_resolution_passes;
			const auto find_candidate = [&candidates](MultiwayPublicStateId id) {
				const auto it = std::lower_bound(candidates.begin(), candidates.end(), id, [](const auto& candidate, MultiwayPublicStateId value) {
					return candidate.id < value;
				});
				return it == candidates.end() || it->id != id
					? candidates.size()
					: static_cast<std::size_t>(it - candidates.begin());
			};
			for (std::size_t index = 0U; index < candidates.size(); ++index)
			{
				if (colors[index] != 0U)
					continue;
				stack.clear();
				std::size_t current = index;
				while (colors[current] == 0U)
				{
					colors[current] = 1U;
					stack.push_back(current);
					const auto parent_id = candidates[current].parent_id;
					if (parent_id.value == 0U)
					{
						if (candidates[current].id != coordinator.root().public_state.id && !coordinator.has_public_state_epoch(candidates[current].id))
							throw std::invalid_argument("multiway discovery contains a non-root state without a parent");
						depths[current] = 0U;
						colors[current] = 2U;
						break;
					}
					++diagnostics.parent_resolution_probes;
					const auto parent_index = find_candidate(parent_id);
					parent_indexes[current] = parent_index;
					if (parent_index == candidates.size())
					{
						if (!coordinator.has_public_state_epoch(parent_id))
							throw std::invalid_argument("multiway discovery contains an unresolved parent");
						depths[current] = 1U;
						colors[current] = 2U;
						break;
					}
					if (colors[parent_index] == 1U)
						throw std::invalid_argument("multiway discovery contains a parent cycle");
					if (colors[parent_index] == 2U)
					{
						if (depths[parent_index] == std::numeric_limits<std::uint32_t>::max())
							throw std::length_error("multiway discovery parent depth exceeds its limit");
						depths[current] = depths[parent_index] + 1U;
						colors[current] = 2U;
						break;
					}
					current = parent_index;
				}
				for (auto reverse = stack.rbegin(); reverse != stack.rend(); ++reverse)
				{
					const auto candidate_index = *reverse;
					if (colors[candidate_index] != 1U)
						continue;
					const auto parent_index = parent_indexes[candidate_index];
					if (parent_index == candidates.size())
						depths[candidate_index] = 1U;
					else
					{
						if (depths[parent_index] == std::numeric_limits<std::uint32_t>::max())
							throw std::length_error("multiway discovery parent depth exceeds its limit");
						depths[candidate_index] = depths[parent_index] + 1U;
					}
					colors[candidate_index] = 2U;
				}
			}
			for (std::size_t index = 0U; index < order.size(); ++index)
				order[index] = index;
			std::sort(order.begin(), order.end(), [&candidates, &depths](std::size_t left, std::size_t right) {
				if (depths[left] != depths[right])
					return depths[left] < depths[right];
				if (candidates[left].id != candidates[right].id)
					return candidates[left].id < candidates[right].id;
				return left < right;
			});
		}
	} // namespace

	namespace detail
	{
		MultiwayDiscoveryMergePath select_multiway_discovery_merge_path(
			std::size_t stream_count) noexcept
		{
			return stream_count > MULTIWAY_DISCOVERY_TOURNAMENT_STREAM_THRESHOLD
				? MultiwayDiscoveryMergePath::Tournament
				: MultiwayDiscoveryMergePath::Reference;
		}

		void merge_multiway_discovery_streams(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& public_states,
			std::vector<MultiwaySparseRowShape>& rows,
			std::vector<std::size_t>& cursors,
			MultiwayAdmissionDiagnostics* diagnostics)
		{
			const auto one_stream = streams.size() == 1U;
			DiscoveryMergeDiagnosticsDelta delta;
			merge_public_state_streams_reference(streams, public_states, cursors, delta);
			merge_row_streams_reference(streams, rows, cursors, delta);
			if (diagnostics == nullptr)
				return;
			diagnostics->discovery_public_state_merge_nanoseconds += delta.public_state_merge_nanoseconds;
			diagnostics->discovery_row_merge_nanoseconds += delta.row_merge_nanoseconds;
			diagnostics->discovery_public_state_source_elements += delta.public_state_source_elements;
			diagnostics->discovery_row_source_elements += delta.row_source_elements;
			diagnostics->discovery_public_descriptor_copy_count += delta.public_descriptor_copy_count;
			diagnostics->discovery_public_descriptor_copy_bytes += delta.public_descriptor_copy_bytes;
			diagnostics->discovery_nested_descriptor_copy_count += delta.nested_descriptor_copy_count;
			diagnostics->discovery_nested_descriptor_copy_bytes += delta.nested_descriptor_copy_bytes;
			diagnostics->discovery_output_capacity_reuse_events += delta.output_capacity_reuse_events;
			diagnostics->discovery_output_capacity_reuse_bytes += delta.output_capacity_reuse_bytes;
			diagnostics->discovery_public_state_duplicate_candidates += delta.public_state_duplicate_candidates;
			diagnostics->discovery_row_duplicate_candidates += delta.row_duplicate_candidates;
			if (one_stream)
			{
				++diagnostics->discovery_single_stream_batches;
				++diagnostics->discovery_one_stream_fast_path_uses;
			}
		}

		void merge_multiway_discovery_streams(
			const std::vector<const MultiwayDiscoveryStream*>& streams,
			std::vector<MultiwayPublicStateDescriptor>& public_states,
			std::vector<MultiwaySparseRowShape>& rows,
			MultiwayDiscoveryMergeScratch& scratch,
			MultiwayDiscoveryMergePath path,
			MultiwayAdmissionDiagnostics* diagnostics)
		{
			const auto one_stream = streams.size() == 1U;
			if (path == MultiwayDiscoveryMergePath::Automatic)
				path = select_multiway_discovery_merge_path(streams.size());
			if (scratch.cursors.capacity() < streams.size() || (path == MultiwayDiscoveryMergePath::Tournament && scratch.tournament.capacity() < streams.size()))
				throw std::length_error("multiway discovery merge scratch is not preallocated for the stream count");
			scratch.cursors.resize(streams.size());
			if (path == MultiwayDiscoveryMergePath::Tournament)
				scratch.tournament.resize(streams.size());
			DiscoveryMergeDiagnosticsDelta delta;
			if (path == MultiwayDiscoveryMergePath::Tournament)
			{
				merge_public_state_streams_tournament(streams, public_states, scratch.cursors, scratch.tournament, delta);
				merge_row_streams_tournament(streams, rows, scratch.cursors, scratch.tournament, delta);
			}
			else
			{
				merge_public_state_streams_reference(streams, public_states, scratch.cursors, delta);
				merge_row_streams_reference(streams, rows, scratch.cursors, delta);
			}
			if (diagnostics == nullptr)
				return;
			diagnostics->discovery_public_state_merge_nanoseconds += delta.public_state_merge_nanoseconds;
			diagnostics->discovery_row_merge_nanoseconds += delta.row_merge_nanoseconds;
			diagnostics->discovery_public_state_source_elements += delta.public_state_source_elements;
			diagnostics->discovery_row_source_elements += delta.row_source_elements;
			diagnostics->discovery_public_descriptor_copy_count += delta.public_descriptor_copy_count;
			diagnostics->discovery_public_descriptor_copy_bytes += delta.public_descriptor_copy_bytes;
			diagnostics->discovery_nested_descriptor_copy_count += delta.nested_descriptor_copy_count;
			diagnostics->discovery_nested_descriptor_copy_bytes += delta.nested_descriptor_copy_bytes;
			diagnostics->discovery_output_capacity_reuse_events += delta.output_capacity_reuse_events;
			diagnostics->discovery_output_capacity_reuse_bytes += delta.output_capacity_reuse_bytes;
			diagnostics->discovery_public_state_duplicate_candidates += delta.public_state_duplicate_candidates;
			diagnostics->discovery_row_duplicate_candidates += delta.row_duplicate_candidates;
			if (one_stream)
			{
				++diagnostics->discovery_single_stream_batches;
				++diagnostics->discovery_one_stream_fast_path_uses;
			}
		}

		void build_multiway_parent_first_order(
			const std::vector<MultiwayPublicStateDescriptor>& candidates,
			const MultiwaySolverCoordinator& coordinator,
			MultiwayAdmissionDiagnostics& diagnostics,
			MultiwayDiscoveryParentOrderScratch& scratch)
		{
			build_parent_first_order(
				candidates, coordinator, diagnostics, scratch.order, scratch.parent_indexes, scratch.depths,
				scratch.colors, scratch.stack);
		}
	} // namespace detail

	bool MultiwayDiscoveryStream::try_append_public_state(const MultiwayPublicStateDescriptor& state)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.append_public_state");
		return try_append_public_state(MultiwayPublicBuilder::view_of(state));
	}

	bool MultiwayDiscoveryStream::try_append_public_state(const MultiwayPublicStateView& state)
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.append_public_state_view");
		const auto fail_capacity = [this]() noexcept {
			overflowed_ = true;
			public_state_capacity_exhausted_ = true;
			return false;
		};
		if (public_state_records_.size() >= public_state_capacity_ ||
			(!allow_payload_growth_ && (history_arena_.size() > history_entry_capacity_ ||
				state.history_count > history_entry_capacity_ - history_arena_.size() ||
				menu_arena_.size() > menu_entry_capacity_ ||
				state.legal_action_count > menu_entry_capacity_ - menu_arena_.size())))
			return fail_capacity();
		if (state.id == nullptr || state.parent_id == nullptr || state.incoming_edge == nullptr ||
			state.canonical_history_id == nullptr || state.board_runout == nullptr ||
			((state.betting == nullptr) == (state.fixed_betting == nullptr)) ||
			(state.history_count != 0U && state.history == nullptr) ||
			(state.board_count != 0U && state.board == nullptr) ||
			(state.legal_action_count != 0U && state.legal_actions == nullptr))
			throw std::invalid_argument("multiway discovery public-state view is incomplete");
		if (state.board_count > 5U || state.legal_action_count > MULTIWAY_MAX_TRAVERSAL_ACTIONS)
			throw std::length_error("multiway discovery public-state view exceeds fixed capacity");
		if (state.history_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
			sizeof(MultiwayPublicHistoryEntry))
			throw std::length_error("multiway discovery history length is not representable");
		if (state.legal_action_count > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) /
			sizeof(MultiwayActionDescriptor))
			throw std::length_error("multiway discovery menu length is not representable");
		if (state.history_count > std::numeric_limits<std::size_t>::max() - history_arena_.size() ||
			state.legal_action_count > std::numeric_limits<std::size_t>::max() - menu_arena_.size())
			throw std::length_error("multiway discovery payload capacity overflows size_t");

		MultiwayDiscoveryRecord record;
		record.id = *state.id;
		record.parent_id = *state.parent_id;
		record.canonical_history_id = *state.canonical_history_id;
		copy_discovery_betting(state, record.betting);
		record.board_runout = *state.board_runout;
		record.board_count = static_cast<std::uint8_t>(state.board_count);
		if (state.board_count != 0U)
			std::copy_n(state.board, state.board_count, record.board.begin());
		record.legal_action_count = static_cast<std::uint8_t>(state.legal_action_count);
		record.history_count = state.history_count;
		record.history_offset = history_arena_.size();
		record.legal_action_offset = menu_arena_.size();
		record.incoming_kind = state.incoming_edge->kind;
		record.incoming_action = state.incoming_edge->action;
		record.dealt_card = state.incoming_edge->dealt_card;
		if (state.incoming_edge->dealt_cards.size() > record.dealt_cards.size() ||
			state.incoming_edge->transition_board.size() > record.transition_board.size())
			throw std::length_error("multiway discovery parent edge exceeds fixed capacity");
		record.dealt_card_count = static_cast<std::uint8_t>(state.incoming_edge->dealt_cards.size());
		record.transition_board_count = static_cast<std::uint8_t>(state.incoming_edge->transition_board.size());
		if (record.dealt_card_count != 0U)
			std::copy(state.incoming_edge->dealt_cards.begin(), state.incoming_edge->dealt_cards.end(), record.dealt_cards.begin());
		if (record.transition_board_count != 0U)
			std::copy(state.incoming_edge->transition_board.begin(), state.incoming_edge->transition_board.end(), record.transition_board.begin());
		const auto required_history_size = history_arena_.size() + state.history_count;
		const auto required_menu_size = menu_arena_.size() + state.legal_action_count;
		std::vector<MultiwayPublicHistoryEntry> staged_history;
		const auto* history_source = state.history;
		if (pointer_starts_in_vector(history_arena_, history_source))
		{
			staged_history.assign(state.history, state.history + state.history_count);
			history_source = staged_history.data();
		}
		std::vector<MultiwayActionDescriptor> staged_menu;
		const auto* menu_source = state.legal_actions;
		if (pointer_starts_in_vector(menu_arena_, menu_source))
		{
			staged_menu.assign(state.legal_actions, state.legal_actions + state.legal_action_count);
			menu_source = staged_menu.data();
		}
		if (required_history_size > history_arena_.capacity() || required_menu_size > menu_arena_.capacity())
		{
			if (!allow_payload_growth_)
				return fail_capacity();
			if (required_history_size > history_arena_.capacity())
				history_arena_.reserve(required_history_size);
			if (required_menu_size > menu_arena_.capacity())
				menu_arena_.reserve(required_menu_size);
		}
		const auto old_history_size = history_arena_.size();
		const auto old_menu_size = menu_arena_.size();
		try
		{
			if (state.history_count != 0U)
				history_arena_.insert(history_arena_.end(), history_source, history_source + state.history_count);
			if (state.legal_action_count != 0U)
				menu_arena_.insert(menu_arena_.end(), menu_source, menu_source + state.legal_action_count);
			public_state_records_.push_back(record);
		}
		catch (...)
		{
			history_arena_.resize(old_history_size);
			menu_arena_.resize(old_menu_size);
			throw;
		}
		compatibility_public_states_current_ = false;
		return true;
	}

	MultiwayPublicStateDescriptor MultiwayDiscoveryStream::materialize_public_state(std::size_t index) const
	{
		const auto& record = public_state_records_[index];
		MultiwayPublicParentEdge edge;
		edge.dealt_cards.reserve(3U);
		edge.transition_board.reserve(5U);
		if (record.dealt_card_count != 0U)
			edge.dealt_cards.assign(record.dealt_cards.begin(), record.dealt_cards.begin() + record.dealt_card_count);
		if (record.transition_board_count != 0U)
			edge.transition_board.assign(record.transition_board.begin(), record.transition_board.begin() + record.transition_board_count);
		edge.kind = record.incoming_kind;
		edge.action = record.incoming_action;
		edge.dealt_card = record.dealt_card;
		const auto* history = record.history_count == 0U
			? nullptr
			: history_arena_.data() + record.history_offset;
		const auto* actions = record.legal_action_count == 0U
			? nullptr
			: menu_arena_.data() + record.legal_action_offset;
		MultiwayPublicStateDescriptor result;
		result.id = record.id;
		result.parent_id = record.parent_id;
		result.incoming_edge = std::move(edge);
		result.canonical_history_id = record.canonical_history_id;
		const auto copy_values = [](auto& destination, const auto& source, std::size_t count) {
			if (count != 0U)
				destination.assign(source.begin(), source.begin() + count);
		};
		copy_values(result.betting.stacks, record.betting.stacks, record.betting.stacks_count);
		copy_values(result.betting.contributions, record.betting.contributions, record.betting.contributions_count);
		copy_values(result.betting.street_contributions, record.betting.street_contributions, record.betting.street_contributions_count);
		copy_values(result.betting.folded, record.betting.folded, record.betting.folded_count);
		copy_values(result.betting.all_in, record.betting.all_in, record.betting.all_in_count);
		copy_values(result.betting.may_raise, record.betting.may_raise, record.betting.may_raise_count);
		copy_values(result.betting.pending, record.betting.pending, record.betting.pending_count);
		copy_values(result.betting.has_acted, record.betting.has_acted, record.betting.has_acted_count);
		copy_values(result.betting.bet_faced_when_acted, record.betting.bet_faced_when_acted, record.betting.bet_faced_when_acted_count);
		result.betting.current_player = record.betting.current_player;
		result.betting.last_aggressor = record.betting.last_aggressor;
		result.betting.current_bet = record.betting.current_bet;
		result.betting.last_full_raise_size = record.betting.last_full_raise_size;
		result.betting.big_blind = record.betting.big_blind;
		result.betting.street = record.betting.street;
		result.board_runout = record.board_runout;
		copy_values(result.board, record.board, record.board_count);
		if (record.history_count != 0U)
			result.history.assign(history, history + record.history_count);
		if (record.legal_action_count != 0U)
			result.legal_actions.assign(actions, actions + record.legal_action_count);
		return result;
	}

	const std::vector<MultiwayPublicStateDescriptor>& MultiwayDiscoveryStream::public_states() const
	{
		if (compatibility_public_states_current_)
			return compatibility_public_states_;
		compatibility_public_states_.clear();
		compatibility_public_states_.reserve(public_state_records_.size());
		for (std::size_t index = 0U; index < public_state_records_.size(); ++index)
			compatibility_public_states_.push_back(materialize_public_state(index));
		compatibility_public_states_current_ = true;
		return compatibility_public_states_;
	}

	bool MultiwayDiscoveryStream::try_append_row(const MultiwaySparseRowShape& shape) noexcept
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.append_row");
		if (rows_.size() >= row_capacity_)
		{
			overflowed_ = true;
			row_capacity_exhausted_ = true;
			return false;
		}
		rows_.push_back(shape);
		return true;
	}

	void MultiwayDiscoveryStream::rewind() noexcept
	{
		compatibility_public_states_current_ = false;
		public_state_records_.clear();
		history_arena_.clear();
		menu_arena_.clear();
		rewind_order_scratch_.clear();
		rows_.clear();
		overflowed_ = false;
		public_state_capacity_exhausted_ = false;
		row_capacity_exhausted_ = false;
		terminal_visits_ = 0U;
		leaf_visits_ = 0U;
		missing_lookup_requests_ = 0U;
	}

	void MultiwayDiscoveryStream::rewind_to(
		std::size_t public_state_count,
		std::size_t row_count,
		std::uint64_t terminal_visits,
		std::uint64_t leaf_visits,
		std::uint64_t missing_lookup_requests) noexcept
	{
		compatibility_public_states_current_ = false;
		const auto retained_record_count = std::min(public_state_count, public_state_records_.size());
		std::size_t retained_history_entries = 0U;
		std::size_t retained_menu_entries = 0U;
		for (std::size_t index = 0U; index < retained_record_count; ++index)
		{
			const auto& record = public_state_records_[index];
			if (record.history_offset > history_arena_.size() ||
				record.history_count > history_arena_.size() - record.history_offset ||
				record.legal_action_offset > menu_arena_.size() ||
				record.legal_action_count > menu_arena_.size() - record.legal_action_offset ||
				record.history_count > history_arena_.size() - retained_history_entries ||
				record.legal_action_count > menu_arena_.size() - retained_menu_entries)
			{
				return;
			}
			retained_history_entries += record.history_count;
			retained_menu_entries += record.legal_action_count;
		}
		public_state_records_.resize(retained_record_count);

		rewind_order_scratch_.resize(retained_record_count);
		for (std::size_t index = 0U; index < retained_record_count; ++index)
			rewind_order_scratch_[index] = index;
		std::sort(rewind_order_scratch_.begin(), rewind_order_scratch_.end(), [this](std::size_t left, std::size_t right) {
			if (public_state_records_[left].history_offset != public_state_records_[right].history_offset)
				return public_state_records_[left].history_offset < public_state_records_[right].history_offset;
			return left < right;
		});
		std::size_t compacted_history_size = 0U;
		for (const auto index : rewind_order_scratch_)
		{
			auto& record = public_state_records_[index];
			const auto source_offset = record.history_offset;
			if (source_offset != compacted_history_size)
				for (std::size_t entry = 0U; entry < record.history_count; ++entry)
					history_arena_[compacted_history_size + entry] = history_arena_[source_offset + entry];
			record.history_offset = compacted_history_size;
			compacted_history_size += record.history_count;
		}
		history_arena_.resize(compacted_history_size);

		for (std::size_t index = 0U; index < retained_record_count; ++index)
			rewind_order_scratch_[index] = index;
		std::sort(rewind_order_scratch_.begin(), rewind_order_scratch_.end(), [this](std::size_t left, std::size_t right) {
			if (public_state_records_[left].legal_action_offset != public_state_records_[right].legal_action_offset)
				return public_state_records_[left].legal_action_offset < public_state_records_[right].legal_action_offset;
			return left < right;
		});
		std::size_t compacted_menu_size = 0U;
		for (const auto index : rewind_order_scratch_)
		{
			auto& record = public_state_records_[index];
			const auto source_offset = record.legal_action_offset;
			if (source_offset != compacted_menu_size)
				for (std::size_t action = 0U; action < record.legal_action_count; ++action)
					menu_arena_[compacted_menu_size + action] = menu_arena_[source_offset + action];
			record.legal_action_offset = compacted_menu_size;
			compacted_menu_size += record.legal_action_count;
		}
		menu_arena_.resize(compacted_menu_size);
		rewind_order_scratch_.clear();
		rows_.resize(std::min(row_count, rows_.size()));
		terminal_visits_ = terminal_visits;
		leaf_visits_ = leaf_visits;
		missing_lookup_requests_ = missing_lookup_requests;
	}

	MultiwayMemoryComponent MultiwayDiscoveryStream::memory_snapshot() const noexcept
	{
		MultiwayMemoryComponent result;
		result.add_buffer(public_state_records_.size(), public_state_records_.capacity(), sizeof(MultiwayDiscoveryRecord));
		result.add_buffer(history_arena_.size(), history_arena_.capacity(), sizeof(MultiwayPublicHistoryEntry));
		result.add_buffer(menu_arena_.size(), menu_arena_.capacity(), sizeof(MultiwayActionDescriptor));
		result.add_buffer(rewind_order_scratch_.size(), rewind_order_scratch_.capacity(), sizeof(std::size_t));
		result.add_buffer(compatibility_public_states_.size(), compatibility_public_states_.capacity(), sizeof(MultiwayPublicStateDescriptor));
		for (const auto& state : compatibility_public_states_)
		{
			result.add_buffer(state.incoming_edge.dealt_cards.size(), state.incoming_edge.dealt_cards.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.incoming_edge.transition_board.size(), state.incoming_edge.transition_board.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.board.size(), state.board.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.history.size(), state.history.capacity(), sizeof(MultiwayPublicHistoryEntry));
			result.add_buffer(state.legal_actions.size(), state.legal_actions.capacity(), sizeof(MultiwayActionDescriptor));
			result.add_buffer(state.betting.stacks.size(), state.betting.stacks.capacity(), sizeof(int));
			result.add_buffer(state.betting.contributions.size(), state.betting.contributions.capacity(), sizeof(int));
			result.add_buffer(state.betting.street_contributions.size(), state.betting.street_contributions.capacity(), sizeof(int));
			result.add_buffer(state.betting.folded.size(), state.betting.folded.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.betting.all_in.size(), state.betting.all_in.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.betting.may_raise.size(), state.betting.may_raise.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.betting.pending.size(), state.betting.pending.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.betting.has_acted.size(), state.betting.has_acted.capacity(), sizeof(std::uint8_t));
			result.add_buffer(state.betting.bet_faced_when_acted.size(), state.betting.bet_faced_when_acted.capacity(), sizeof(int));
		}
		result.add_buffer(rows_.size(), rows_.capacity(), sizeof(MultiwaySparseRowShape));
		return result;
	}

	void MultiwayDiscoveryStream::sort_fixed_order() noexcept
	{
		compatibility_public_states_current_ = false;
		std::sort(public_state_records_.begin(), public_state_records_.end(), discovery_record_less);
		std::sort(rows_.begin(), rows_.end(), row_shape_less);
	}

	void MultiwayDiscoveryStream::prepare_for_merge()
	{
		TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.prepare_for_merge");
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.sort");
			sort_fixed_order();
		}
		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.deduplicate_public_states");
			auto public_state_output = public_state_records_.begin();
			for (auto candidate = public_state_records_.begin(); candidate != public_state_records_.end(); ++candidate)
			{
				if (public_state_output != public_state_records_.begin() &&
					(public_state_output - 1)->id == candidate->id)
				{
					if (!record_compatible(
						*this, *(public_state_output - 1), *this, *candidate))
						throw std::invalid_argument("multiway worker discovery found conflicting public-state descriptors");
					continue;
				}
				if (public_state_output != candidate)
					*public_state_output = std::move(*candidate);
				++public_state_output;
			}
			public_state_records_.erase(public_state_output, public_state_records_.end());
		}

		{
			TEXASSOLVER_TRACY_ZONE_SCOPED("mw.worker.discovery.deduplicate_rows");
			auto row_output = rows_.begin();
			for (auto candidate = rows_.begin(); candidate != rows_.end(); ++candidate)
			{
				if (row_output != rows_.begin() && (row_output - 1)->infoset == candidate->infoset)
				{
					if ((row_output - 1)->bucket_count != candidate->bucket_count || (row_output - 1)->action_count != candidate->action_count)
						throw std::invalid_argument("multiway worker discovery found conflicting row shapes");
					continue;
				}
				if (row_output != candidate)
					*row_output = *candidate;
				++row_output;
			}
			rows_.erase(row_output, rows_.end());
		}
	}
} // namespace texas::solver::multiway
