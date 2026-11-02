#include "multiway_external_storage_detail.hpp"

#include <atomic>
#include <limits>

namespace texas::solver::multiway
{
	namespace
	{
		constexpr std::size_t kDirectoryMaximumProbes = 16U;

		std::uint64_t allocate_row_index_identity()
		{
			static std::atomic<std::uint64_t> next_identity{ 1U };
			auto identity = next_identity.load(std::memory_order_relaxed);
			while (identity != 0U && identity != std::numeric_limits<std::uint64_t>::max())
			{
				if (next_identity.compare_exchange_weak(identity, identity + 1U,
						std::memory_order_relaxed, std::memory_order_relaxed))
					return identity;
			}
			throw std::overflow_error("external row-index identity space is exhausted");
		}
	}

	MultiwayExternalRowIndex::MultiwayExternalRowIndex(
		MultiwayExternalStorageConfig config, std::uint32_t page_width,
		std::uint64_t resident_directory_budget_bytes,
		std::uint64_t staged_directory_budget_bytes, bool defer_directory_publication)
		: instance_identity_(allocate_row_index_identity()),
		  store_(std::move(config), 8U + 6U * 24U), page_width_(page_width),
		  resident_directory_(directory_slot_count(resident_directory_budget_bytes)),
		  staged_directory_(directory_slot_count(staged_directory_budget_bytes)),
		  resident_entry_limit_(directory_entry_limit(resident_directory_.size())),
		  staged_entry_limit_(directory_entry_limit(staged_directory_.size())),
		  defer_directory_publication_(defer_directory_publication)
	{
		if (page_width_ == 0U)
			throw std::invalid_argument("external row index requires a positive page width");
		std::vector<std::uint8_t> allocator;
		if (store_.lookup(0U, allocator))
		{
			if (allocator.size() != 8U + 6U * 24U || read_u32(allocator.data()) != 0x3152574dU || read_u32(allocator.data() + 4U) != 1U || read_u64(allocator.data() + 8U) == 0U)
				throw std::invalid_argument("external row page-id allocator record is invalid");
			next_page_id_ = read_u64(allocator.data() + 8U);
		}
		else if (store_.record_count() != 0U)
			throw std::invalid_argument("external row index is missing its page-id allocator record");
		rebuild_directory();
	}

	std::size_t MultiwayExternalRowIndex::directory_slot_count(std::uint64_t byte_budget) noexcept
	{
		return static_cast<std::size_t>(std::min<std::uint64_t>(byte_budget / sizeof(DirectoryEntry),
			std::numeric_limits<std::size_t>::max()));
	}

	std::size_t MultiwayExternalRowIndex::directory_entry_limit(std::size_t slot_count) noexcept
	{
		return (slot_count / 10U) * 7U + ((slot_count % 10U) * 7U) / 10U;
	}

	MultiwayExternalRowIndex::DirectoryCapacity
	MultiwayExternalRowIndex::directory_capacity_for_budgets(
		std::uint64_t resident_budget_bytes, std::uint64_t staged_budget_bytes) noexcept
	{
		DirectoryCapacity result{};
		result.resident_slots = directory_slot_count(resident_budget_bytes);
		result.staged_slots = directory_slot_count(staged_budget_bytes);
		result.resident_bytes = static_cast<std::uint64_t>(result.resident_slots) * sizeof(DirectoryEntry);
		result.staged_bytes = static_cast<std::uint64_t>(result.staged_slots) * sizeof(DirectoryEntry);
		return result;
	}

	std::size_t MultiwayExternalRowIndex::directory_hash(std::uint64_t state_id) noexcept
	{
		state_id ^= state_id >> 30U;
		state_id *= 0xbf58476d1ce4e5b9ULL;
		state_id ^= state_id >> 27U;
		state_id *= 0x94d049bb133111ebULL;
		state_id ^= state_id >> 31U;
		return static_cast<std::size_t>(state_id);
	}

	MultiwayExternalRowIndex::DirectoryEntry*
	MultiwayExternalRowIndex::find_directory_entry(
		std::vector<DirectoryEntry>& slots, std::uint64_t state_id) noexcept
	{
		if (state_id == 0U || slots.empty())
			return nullptr;
		const auto start = directory_hash(state_id) % slots.size();
		const auto probe_limit = std::min(slots.size(), kDirectoryMaximumProbes);
		for (std::size_t probe = 0U; probe < probe_limit; ++probe)
		{
			auto& entry = slots[(start + probe) % slots.size()];
			if (entry.state_id == state_id)
				return &entry;
			if (entry.state_id == 0U)
				return nullptr;
		}
		return nullptr;
	}

	const MultiwayExternalRowIndex::DirectoryEntry*
	MultiwayExternalRowIndex::find_directory_entry(
		const std::vector<DirectoryEntry>& slots, std::uint64_t state_id) noexcept
	{
		return find_directory_entry(const_cast<std::vector<DirectoryEntry>&>(slots), state_id);
	}

	bool MultiwayExternalRowIndex::insert_directory_entry(
		std::vector<DirectoryEntry>& slots, std::size_t entry_limit,
		std::size_t& entry_count, const DirectoryEntry& entry) noexcept
	{
		if (entry.state_id == 0U || slots.empty())
			return false;
		const auto start = directory_hash(entry.state_id) % slots.size();
		const auto probe_limit = std::min(slots.size(), kDirectoryMaximumProbes);
		for (std::size_t probe = 0U; probe < probe_limit; ++probe)
		{
			auto& candidate = slots[(start + probe) % slots.size()];
			if (candidate.state_id == entry.state_id)
			{
				candidate = entry;
				return true;
			}
			if (candidate.state_id == 0U)
			{
				if (entry_count >= entry_limit)
					return false;
				candidate = entry;
				++entry_count;
				return true;
			}
		}
		return false;
	}

	void MultiwayExternalRowIndex::rebuild_directory()
	{
		if (resident_directory_.empty())
			return;
		struct RebuildContext
		{
			MultiwayExternalRowIndex* index;
		};
		RebuildContext context{ this };
		const auto visit = [](void* raw, const MultiwayExternalRowBinding& binding) -> bool {
			auto& index = *static_cast<RebuildContext*>(raw)->index;
			const auto state_id = binding.public_state().value;
			auto* entry = find_directory_entry(index.resident_directory_, state_id);
			if (entry == nullptr)
			{
				DirectoryEntry fresh{};
				fresh.state_id = state_id;
				if (!insert_directory_entry(index.resident_directory_, index.resident_entry_limit_,
						index.resident_entry_count_, fresh))
					return true;
				entry = find_directory_entry(index.resident_directory_, state_id);
			}
			const auto seat = static_cast<std::size_t>(binding.seat());
			entry->seats[seat] = { binding.bucket_count(), binding.action_count(),
				binding.first_page_id(), binding.page_count() };
			entry->seat_mask |= static_cast<std::uint8_t>(1U << seat);
			return true;
		};
		// Keep scanning after capacity is exhausted so visit_ordered_rows validates
		// every durable state and absent-seat payload.
		static_cast<void>(visit_ordered_rows(visit, &context));
	}

	void MultiwayExternalRowIndex::cache_durable_records(
		const std::vector<MultiwayExternalRecord>& records) noexcept
	{
		for (std::size_t index = 1U; index < records.size(); ++index)
		{
			const auto& record = records[index];
			if (record.key == 0U || record.payload.size() != 8U + 6U * 24U)
				continue;
			DirectoryEntry entry{};
			entry.state_id = record.key;
			for (std::size_t seat = 0U; seat < 6U; ++seat)
			{
				const auto slot = 8U + seat * 24U;
				if (record.payload[slot] != 1U)
					continue;
				auto& row = entry.seats[seat];
				row.action_count = record.payload[slot + 1U];
				row.bucket_count = read_u32(record.payload.data() + slot + 4U);
				row.first_page_id = read_u64(record.payload.data() + slot + 8U);
				row.page_count = read_u32(record.payload.data() + slot + 16U);
				entry.seat_mask |= static_cast<std::uint8_t>(1U << seat);
			}
			if (defer_directory_publication_)
			{
				if (!insert_directory_entry(staged_directory_, staged_entry_limit_,
						staged_entry_count_, entry))
				{
					static_cast<void>(insert_directory_entry(resident_directory_,
						resident_entry_limit_, resident_entry_count_, entry));
				}
			}
			else
				static_cast<void>(insert_directory_entry(resident_directory_, resident_entry_limit_,
					resident_entry_count_, entry));
		}
		if (defer_directory_publication_)
			staged_directory_pending_ = true;
	}

	std::uint8_t MultiwayExternalRowIndex::lookup_cached(
		std::uint64_t state_id, std::int32_t seat,
		MultiwayExternalRowMetadata& output, bool include_staged) const noexcept
	{
		if (directory_invalid_)
			return 0U;
		const DirectoryEntry* entry = nullptr;
		if (include_staged)
			entry = find_directory_entry(staged_directory_, state_id);
		if (entry == nullptr)
			entry = find_directory_entry(resident_directory_, state_id);
		if (entry == nullptr)
			return 0U;
		if ((entry->seat_mask & static_cast<std::uint8_t>(1U << seat)) == 0U)
			return 1U;
		output = entry->seats[static_cast<std::size_t>(seat)];
		return 2U;
	}

	void MultiwayExternalRowIndex::publish_staged_directory() noexcept
	{
		if (!defer_directory_publication_ || !staged_directory_pending_)
			return;
		for (const auto& entry : staged_directory_)
			if (entry.state_id != 0U)
				static_cast<void>(insert_directory_entry(resident_directory_,
					resident_entry_limit_, resident_entry_count_, entry));
		std::fill(staged_directory_.begin(), staged_directory_.end(), DirectoryEntry{});
		staged_entry_count_ = 0U;
		staged_directory_pending_ = false;
	}

	void MultiwayExternalRowIndex::append_batch(std::uint64_t batch_number,
		std::uint64_t merge_fingerprint, const std::vector<MultiwaySparseRowShape>& rows,
		std::uint64_t& next_page_id)
	{
		append_batch_impl(batch_number, merge_fingerprint, rows, next_page_id, nullptr);
	}

	void MultiwayExternalRowIndex::append_batch(std::uint64_t batch_number,
		std::uint64_t merge_fingerprint, const std::vector<MultiwaySparseRowShape>& rows,
		std::uint64_t& next_page_id,
		const MultiwayExternalRowLookupScratch& validated_lookup)
	{
		append_batch_impl(batch_number, merge_fingerprint, rows, next_page_id,
			&validated_lookup);
	}

	void MultiwayExternalRowIndex::append_batch_impl(std::uint64_t batch_number,
		std::uint64_t merge_fingerprint, const std::vector<MultiwaySparseRowShape>& rows,
		std::uint64_t& next_page_id,
		const MultiwayExternalRowLookupScratch* validated_lookup)
	{
		if (rows.empty())
			return;
		constexpr std::uint64_t row_payload_bytes = 8U + 6U * 24U;
		const auto wal_limit = store_.maximum_batch_bytes();
		const auto row_record_width = 8U + row_payload_bytes;
		const auto segment_record_capacity = store_.segment_target_bytes() / row_record_width;
		if (wal_limit < 48U + 2U * row_record_width || rows.size() > (wal_limit - 48U) / row_record_width - 1U || segment_record_capacity == 0U || rows.size() > segment_record_capacity - 1U)
			throw std::length_error("external row admission exceeds its bounded WAL or segment");
		constexpr std::uint32_t row_magic = 0x3152574dU;
		constexpr std::uint32_t row_schema = 1U;
		std::vector<std::size_t> order(rows.size());
		for (std::size_t index = 0U; index < order.size(); ++index)
			order[index] = index;
		std::sort(order.begin(), order.end(), [&rows](std::size_t left, std::size_t right) {
			const auto& a = rows[left].infoset;
			const auto& b = rows[right].infoset;
			return a.public_state.value != b.public_state.value
				? a.public_state.value < b.public_state.value
				: a.seat < b.seat;
		});
		std::vector<MultiwayExternalRecord> records;
		records.reserve(rows.size() + 1U);
		if (next_page_id != next_page_id_)
			throw std::invalid_argument("external row page-id allocator does not match the durable generation");
		auto candidate_next_page_id = next_page_id;
		std::vector<std::uint64_t> sorted_state_ids;
		sorted_state_ids.reserve(rows.size());
		std::size_t cursor = 0U;
		while (cursor < order.size())
		{
			const auto& first_row = rows[order[cursor]];
			const auto state_id = first_row.infoset.public_state.value;
			if (state_id == 0U)
				throw std::invalid_argument("external row state id is invalid");
			std::vector<std::uint8_t> payload(8U + 6U * 24U, 0U);
			for (unsigned shift = 0U; shift < 32U; shift += 8U)
			{
				payload[shift / 8U] = static_cast<std::uint8_t>(row_magic >> shift);
				payload[4U + shift / 8U] = static_cast<std::uint8_t>(row_schema >> shift);
			}
			sorted_state_ids.push_back(state_id);
			records.push_back({ state_id, std::move(payload) });
			while (cursor < order.size() && rows[order[cursor]].infoset.public_state.value == state_id)
				++cursor;
		}
#pragma pack(push, 8)
		struct ExistingRowContext
		{
			std::vector<MultiwayExternalRecord>* records = nullptr;
			std::size_t next_record = 0U;
		};
#pragma pack(pop)
		bool reused_validated_records = validated_lookup != nullptr &&
			validated_lookup->lookup_complete_ && !validated_lookup->includes_staged_ &&
			!validated_lookup->directory_was_invalid_ &&
			validated_lookup->index_identity_ == instance_identity_ &&
			validated_lookup->row_generation_ == store_.generation();
		if (reused_validated_records)
		{
			for (const auto& record : records)
			{
				const auto found = std::lower_bound(validated_lookup->states_.begin(),
					validated_lookup->states_.end(), record.key,
					[](const MultiwayExternalRowLookupState& state, std::uint64_t key) {
						return state.state_id < key;
					});
				if (found == validated_lookup->states_.end() || found->state_id != record.key)
				{
					reused_validated_records = false;
					break;
				}
			}
		}
		if (reused_validated_records)
		{
			cursor = 0U;
			for (std::size_t record_index = 0U; record_index < records.size(); ++record_index)
			{
				const auto state_id = records[record_index].key;
				const auto found = std::lower_bound(validated_lookup->states_.begin(),
					validated_lookup->states_.end(), state_id,
					[](const MultiwayExternalRowLookupState& state, std::uint64_t key) {
						return state.state_id < key;
					});
				auto& payload = records[record_index].payload;
				if (found->record_present)
				{
					for (std::size_t seat = 0U; seat < found->seats.size(); ++seat)
					{
						if ((found->seat_mask & static_cast<std::uint8_t>(1U << seat)) == 0U)
							continue;
						const auto& row = found->seats[seat];
						const auto slot = 8U + seat * 24U;
						payload[slot] = 1U;
						payload[slot + 1U] = row.action_count;
						for (unsigned shift = 0U; shift < 32U; shift += 8U)
							payload[slot + 4U + shift / 8U] = static_cast<std::uint8_t>(row.bucket_count >> shift);
						for (unsigned shift = 0U; shift < 64U; shift += 8U)
							payload[slot + 8U + shift / 8U] = static_cast<std::uint8_t>(row.first_page_id >> shift);
						for (unsigned shift = 0U; shift < 32U; shift += 8U)
							payload[slot + 16U + shift / 8U] = static_cast<std::uint8_t>(row.page_count >> shift);
					}
				}
				const auto first_in_state = cursor;
				while (cursor < order.size() && rows[order[cursor]].infoset.public_state.value == state_id)
				{
					const auto seat = rows[order[cursor]].infoset.seat;
					if (seat < 0 || seat >= 6 ||
						(found->seat_mask & static_cast<std::uint8_t>(1U << seat)) != 0U)
					{
						reused_validated_records = false;
						break;
					}
					++cursor;
				}
				if (!reused_validated_records)
				{
					cursor = first_in_state;
					break;
				}
			}
		}
		ExistingRowContext existing_rows{ &records, 0U };
		const auto copy_existing_row = [](void* raw_context, std::uint64_t state_id,
										   const std::uint8_t* payload, std::size_t payload_size) -> bool {
			auto& current = *static_cast<ExistingRowContext*>(raw_context);
			while (current.next_record < current.records->size() && (*current.records)[current.next_record].key < state_id)
				++current.next_record;
			if (current.next_record == current.records->size() || (*current.records)[current.next_record].key != state_id)
				throw std::logic_error("external row lookup returned an unrequested state");
			constexpr std::size_t row_payload_size = 8U + 6U * 24U;
			constexpr std::uint32_t expected_magic = 0x3152574dU;
			constexpr std::uint32_t expected_schema = 1U;
			if (payload_size != row_payload_size || read_u32(payload) != expected_magic || read_u32(payload + 4U) != expected_schema)
				throw std::invalid_argument("external row metadata record schema is invalid");
			auto& output = (*current.records)[current.next_record].payload;
			std::copy_n(payload, row_payload_size, output.data());
			++current.next_record;
			return true;
		};
		if (!reused_validated_records)
		{
			for (std::size_t index = 0U; index < records.size(); ++index)
			{
				auto& payload = records[index].payload;
				std::fill(payload.begin(), payload.end(), 0U);
				for (unsigned shift = 0U; shift < 32U; shift += 8U)
				{
					payload[shift / 8U] = static_cast<std::uint8_t>(row_magic >> shift);
					payload[4U + shift / 8U] = static_cast<std::uint8_t>(row_schema >> shift);
				}
			}
			static_cast<void>(store_.visit_matching_records(sorted_state_ids,
				copy_existing_row, &existing_rows));
		}

		cursor = 0U;
		std::size_t record_index = 0U;
		while (cursor < order.size())
		{
			const auto state_id = rows[order[cursor]].infoset.public_state.value;
			if (record_index >= records.size() || records[record_index].key != state_id)
				throw std::logic_error("external row output records are not aligned with sorted rows");
			auto& payload = records[record_index].payload;
			if (read_u32(payload.data()) != row_magic || read_u32(payload.data() + 4U) != row_schema)
				throw std::invalid_argument("external row metadata record schema is invalid");
			std::int32_t prior_seat = -1;
			while (cursor < order.size() && rows[order[cursor]].infoset.public_state.value == state_id)
			{
				const auto& row = rows[order[cursor]];
				const auto seat = row.infoset.seat;
				if (seat < 0 || seat >= 6 || seat <= prior_seat || row.bucket_count == 0U || row.action_count == 0U || row.action_count > MULTIWAY_MAX_ABSTRACTED_ACTIONS)
					throw std::invalid_argument("external row metadata batch has invalid seat, order, or shape");
				prior_seat = seat;
				const auto slot = 8U + static_cast<std::size_t>(seat) * 24U;
				if (payload[slot] != 0U)
					throw std::invalid_argument("external row index cannot append an existing infoset");
				const auto page_count64 = (static_cast<std::uint64_t>(row.bucket_count) + page_width_ - 1U) / page_width_;
				if (page_count64 > std::numeric_limits<std::uint32_t>::max() || candidate_next_page_id == 0U || page_count64 > std::numeric_limits<std::uint64_t>::max() - candidate_next_page_id)
					throw std::overflow_error("external row page identity overflows");
				payload[slot] = 1U;
				payload[slot + 1U] = row.action_count;
				for (unsigned shift = 0U; shift < 32U; shift += 8U)
					payload[slot + 4U + shift / 8U] = static_cast<std::uint8_t>(row.bucket_count >> shift);
				for (unsigned shift = 0U; shift < 64U; shift += 8U)
					payload[slot + 8U + shift / 8U] = static_cast<std::uint8_t>(candidate_next_page_id >> shift);
				const auto page_count = static_cast<std::uint32_t>(page_count64);
				for (unsigned shift = 0U; shift < 32U; shift += 8U)
					payload[slot + 16U + shift / 8U] = static_cast<std::uint8_t>(page_count >> shift);
				candidate_next_page_id = checked_add(candidate_next_page_id, page_count64);
				++cursor;
			}
			++record_index;
		}
		std::vector<std::uint8_t> allocator_payload(8U + 6U * 24U, 0U);
		for (unsigned shift = 0U; shift < 32U; shift += 8U)
		{
			allocator_payload[shift / 8U] = static_cast<std::uint8_t>(row_magic >> shift);
			allocator_payload[4U + shift / 8U] = static_cast<std::uint8_t>(row_schema >> shift);
		}
		for (unsigned shift = 0U; shift < 64U; shift += 8U)
			allocator_payload[8U + shift / 8U] = static_cast<std::uint8_t>(candidate_next_page_id >> shift);
		records.insert(records.begin(), { 0U, std::move(allocator_payload) });
		try
		{
			store_.append_batch(batch_number, merge_fingerprint, records);
		}
		catch (...)
		{
			directory_invalid_ = true;
			throw;
		}
		next_page_id = candidate_next_page_id;
		next_page_id_ = candidate_next_page_id;
		cache_durable_records(records);
	}

	void MultiwayExternalRowIndex::compact(bool retain_input_runs)
	{
		try
		{
			store_.compact(retain_input_runs);
		}
		catch (...)
		{
			directory_invalid_ = true;
			throw;
		}
	}

	void MultiwayExternalRowIndex::compact_batch_runs(std::uint64_t base_generation)
	{
		try
		{
			store_.compact_batch_runs(base_generation);
		}
		catch (...)
		{
			directory_invalid_ = true;
			throw;
		}
	}

	void MultiwayExternalRowIndex::reclaim_orphans()
	{
		try
		{
			store_.reclaim_orphans();
		}
		catch (...)
		{
			directory_invalid_ = true;
			throw;
		}
	}

	bool MultiwayExternalRowIndex::lookup(MultiwayPublicStateId state,
		std::int32_t seat, MultiwayExternalRowMetadata& output) const
	{
		if (state.value == 0U || seat < 0 || seat >= 6)
			return false;
		if (defer_directory_publication_ && staged_directory_pending_)
			throw std::logic_error("external row committed lookup is unavailable before aggregate publication");
		const auto cached = lookup_cached(state.value, seat, output, false);
		if (cached != 0U)
			return cached == 2U;
		return lookup_durable(state.value, seat, output);
	}

	bool MultiwayExternalRowIndex::lookup_durable(std::uint64_t state_id,
		std::int32_t seat, MultiwayExternalRowMetadata& output) const
	{
		std::array<std::uint8_t, 8U + 6U * 24U> payload{};
		if (!store_.lookup_detailed(state_id, payload.data(), payload.size()))
			return false;
		if (payload.size() != 8U + 6U * 24U || read_u32(payload.data()) != 0x3152574dU || read_u32(payload.data() + 4U) != 1U)
			throw std::invalid_argument("external row metadata record schema is invalid");
		const auto slot = 8U + static_cast<std::size_t>(seat) * 24U;
		if (payload[slot] == 0U)
			return false;
		if (payload[slot] != 1U || payload[slot + 2U] != 0U || payload[slot + 3U] != 0U || read_u32(payload.data() + slot + 20U) != 0U)
			throw std::invalid_argument("external row metadata flags or reserved fields are invalid");
		output.action_count = payload[slot + 1U];
		output.bucket_count = read_u32(payload.data() + slot + 4U);
		output.first_page_id = read_u64(payload.data() + slot + 8U);
		output.page_count = read_u32(payload.data() + slot + 16U);
		if (output.action_count == 0U || output.bucket_count == 0U || output.first_page_id == 0U || output.page_count == 0U)
			throw std::invalid_argument("external row metadata contains an invalid shape");
		const auto expected_pages = (static_cast<std::uint64_t>(output.bucket_count) + page_width_ - 1U) / page_width_;
		if (output.page_count != expected_pages || output.page_count > std::numeric_limits<std::uint64_t>::max() - output.first_page_id)
			throw std::invalid_argument("external row metadata page range is inconsistent");
		return true;
	}

	bool MultiwayExternalRowIndex::lookup_for_coordinator(MultiwayPublicStateId state,
		std::int32_t seat, MultiwayExternalRowMetadata& output) const
	{
		if (state.value == 0U || seat < 0 || seat >= 6)
			return false;
		const auto cached = lookup_cached(state.value, seat, output, true);
		if (cached != 0U)
			return cached == 2U;
		return lookup_durable(state.value, seat, output);
	}

	void MultiwayExternalRowIndex::lookup_rows(
		const std::vector<MultiwaySparseRowShape>& rows,
		std::vector<MultiwayExternalRowMetadata>& output) const
	{
		if (defer_directory_publication_ && staged_directory_pending_)
			throw std::logic_error("external row committed lookup is unavailable before aggregate publication");
		MultiwayExternalRowLookupScratch scratch;
		lookup_rows_impl(rows, output, false, scratch);
	}

	void MultiwayExternalRowIndex::lookup_rows_for_coordinator(
		const std::vector<MultiwaySparseRowShape>& rows,
		std::vector<MultiwayExternalRowMetadata>& output) const
	{
		MultiwayExternalRowLookupScratch scratch;
		lookup_rows_impl(rows, output, true, scratch);
	}

	void MultiwayExternalRowIndex::lookup_rows_for_coordinator(
		const std::vector<MultiwaySparseRowShape>& rows,
		std::vector<MultiwayExternalRowMetadata>& output,
		MultiwayExternalRowLookupScratch& scratch) const
	{
		lookup_rows_impl(rows, output, true, scratch);
	}

	void MultiwayExternalRowIndex::lookup_rows_impl(
		const std::vector<MultiwaySparseRowShape>& rows,
		std::vector<MultiwayExternalRowMetadata>& output, bool include_staged,
		MultiwayExternalRowLookupScratch& scratch) const
	{
		const auto initial_generation = store_.generation();
		scratch.lookup_complete_ = false;
		scratch.includes_staged_ = include_staged && staged_directory_pending_;
		scratch.directory_was_invalid_ = directory_invalid_;
		scratch.index_identity_ = instance_identity_;
		scratch.row_generation_ = 0U;
		auto& queries = scratch.queries_;
		queries.clear();
		if (queries.capacity() < rows.size())
			queries.reserve(rows.size());
		output.assign(rows.size(), MultiwayExternalRowMetadata{});
		for (std::size_t index = 0U; index < rows.size(); ++index)
		{
			const auto& infoset = rows[index].infoset;
			if (infoset.public_state.value != 0U && infoset.seat >= 0 && infoset.seat < 6)
				queries.push_back({ infoset.public_state.value, index, infoset.seat });
		}
		std::sort(queries.begin(), queries.end(), [](const auto& left, const auto& right) {
			return left.state_id != right.state_id
				? left.state_id < right.state_id
				: left.seat != right.seat ? left.seat < right.seat
										  : left.row_index < right.row_index;
		});
		auto& sorted_state_ids = scratch.sorted_state_ids_;
		sorted_state_ids.clear();
		if (sorted_state_ids.capacity() < queries.size())
			sorted_state_ids.reserve(queries.size());
		auto& states = scratch.states_;
		states.clear();
		if (states.capacity() < queries.size())
			states.reserve(queries.size());
		for (const auto& query : queries)
		{
			if (states.empty() || states.back().state_id != query.state_id)
			{
				MultiwayExternalRowLookupState state{};
				state.state_id = query.state_id;
				const DirectoryEntry* entry = nullptr;
				if (!directory_invalid_)
				{
					if (include_staged)
						entry = find_directory_entry(staged_directory_, query.state_id);
					if (entry == nullptr)
						entry = find_directory_entry(resident_directory_, query.state_id);
				}
				if (entry != nullptr)
				{
					state.seat_mask = entry->seat_mask;
					state.record_present = true;
					state.seats = entry->seats;
				}
				else
					sorted_state_ids.push_back(query.state_id);
				states.push_back(state);
			}
		}

#pragma pack(push, 8)
		struct LookupContext
		{
			std::vector<MultiwayExternalRowLookupState>* states = nullptr;
			std::size_t next_state = 0U;
			std::uint32_t page_width = 0U;
		};
#pragma pack(pop)
		LookupContext context{ &states, 0U, page_width_ };
		const auto visit = [](void* raw_context, std::uint64_t state_id,
							   const std::uint8_t* payload, std::size_t payload_size) -> bool {
			auto& current = *static_cast<LookupContext*>(raw_context);
			constexpr std::size_t row_payload_size = 8U + 6U * 24U;
			if (payload == nullptr || payload_size != row_payload_size || read_u32(payload) != 0x3152574dU || read_u32(payload + 4U) != 1U)
				throw std::invalid_argument("external row metadata record schema is invalid");
			while (current.next_state < current.states->size() && (*current.states)[current.next_state].state_id < state_id)
				++current.next_state;
			if (current.next_state == current.states->size() || (*current.states)[current.next_state].state_id != state_id)
				throw std::logic_error("external row lookup returned an unrequested state");
			auto& result = (*current.states)[current.next_state++];
			result.record_present = true;
			for (std::size_t seat = 0U; seat < result.seats.size(); ++seat)
			{
				const auto slot = 8U + seat * 24U;
				if (payload[slot] == 0U)
				{
					for (std::size_t index = slot + 1U; index < slot + 24U; ++index)
						if (payload[index] != 0U)
							throw std::invalid_argument("external row absent-seat metadata is nonzero");
					continue;
				}
				if (payload[slot] != 1U || payload[slot + 2U] != 0U || payload[slot + 3U] != 0U || read_u32(payload + slot + 20U) != 0U)
					throw std::invalid_argument("external row metadata flags or reserved fields are invalid");
				result.seat_mask |= static_cast<std::uint8_t>(1U << seat);
				auto& row = result.seats[seat];
				row.action_count = payload[slot + 1U];
				row.bucket_count = read_u32(payload + slot + 4U);
				row.first_page_id = read_u64(payload + slot + 8U);
				row.page_count = read_u32(payload + slot + 16U);
				if (row.action_count == 0U || row.bucket_count == 0U || row.first_page_id == 0U || row.page_count == 0U)
					throw std::invalid_argument("external row metadata contains an invalid shape");
				const auto expected_pages =
					(static_cast<std::uint64_t>(row.bucket_count) + current.page_width - 1U) / current.page_width;
				if (row.page_count != expected_pages || row.page_count > std::numeric_limits<std::uint64_t>::max() - row.first_page_id)
					throw std::invalid_argument("external row metadata page range is inconsistent");
			}
			return true;
		};
		if (!sorted_state_ids.empty())
			static_cast<void>(store_.visit_matching_records(sorted_state_ids, visit, &context));
		for (const auto& query : queries)
		{
			const auto state = std::lower_bound(states.begin(), states.end(), query.state_id,
				[](const MultiwayExternalRowLookupState& item, std::uint64_t key) {
					return item.state_id < key;
				});
			if (state != states.end() && state->state_id == query.state_id &&
				(state->seat_mask & static_cast<std::uint8_t>(1U << query.seat)) != 0U)
				output[query.row_index] = state->seats[static_cast<std::size_t>(query.seat)];
		}
		if (store_.generation() == initial_generation)
		{
			scratch.row_generation_ = initial_generation;
			scratch.lookup_complete_ = true;
		}
	}

	bool MultiwayExternalRowIndex::visit_ordered_rows(
		OrderedRowVisitor visitor, void* context) const
	{
		if (visitor == nullptr)
			throw std::invalid_argument("external ordered-row visitor is missing");
#pragma pack(push, 8)
		struct VisitorContext
		{
			OrderedRowVisitor visitor;
			void* context;
			std::uint32_t page_width;
			const MultiwayExternalRowIndex* owner;
		};
#pragma pack(pop)
		VisitorContext visitor_context{ visitor, context, page_width_, this };
		const auto visit_record = [](void* opaque, std::uint64_t state_id,
									  const std::uint8_t* payload, std::size_t payload_size) {
			auto& current = *static_cast<VisitorContext*>(opaque);
			constexpr std::size_t row_payload_size = 8U + 6U * 24U;
			constexpr std::uint32_t row_magic = 0x3152574dU;
			constexpr std::uint32_t row_schema = 1U;
			if (payload == nullptr || payload_size != row_payload_size || read_u32(payload) != row_magic || read_u32(payload + 4U) != row_schema)
				throw std::invalid_argument("external ordered row record schema is invalid");
			if (state_id == 0U)
			{
				if (read_u64(payload + 8U) == 0U)
					throw std::invalid_argument("external ordered row page allocator is invalid");
				for (std::size_t index = 16U; index < row_payload_size; ++index)
					if (payload[index] != 0U)
						throw std::invalid_argument("external ordered row allocator reserved bytes are nonzero");
				return true;
			}
			bool found_row = false;
			for (std::int32_t seat = 0; seat < 6; ++seat)
			{
				const auto slot = 8U + static_cast<std::size_t>(seat) * 24U;
				if (payload[slot] == 0U)
				{
					for (std::size_t index = slot + 1U; index < slot + 24U; ++index)
						if (payload[index] != 0U)
							throw std::invalid_argument("external ordered row absent-seat metadata is nonzero");
					continue;
				}
				if (payload[slot] != 1U || payload[slot + 2U] != 0U || payload[slot + 3U] != 0U || read_u32(payload + slot + 20U) != 0U)
					throw std::invalid_argument("external ordered row seat flags are invalid");
				MultiwayExternalRowMetadata row{};
				row.action_count = payload[slot + 1U];
				row.bucket_count = read_u32(payload + slot + 4U);
				row.first_page_id = read_u64(payload + slot + 8U);
				row.page_count = read_u32(payload + slot + 16U);
				const auto expected_pages = (static_cast<std::uint64_t>(row.bucket_count) + current.page_width - 1U) / current.page_width;
				if (row.action_count == 0U || row.action_count > MULTIWAY_MAX_ABSTRACTED_ACTIONS || row.bucket_count == 0U || row.first_page_id == 0U || row.page_count == 0U || row.page_count != expected_pages || row.page_count > std::numeric_limits<std::uint64_t>::max() - row.first_page_id)
					throw std::invalid_argument("external ordered row shape is invalid");
				found_row = true;
				MultiwayExternalRowBinding binding;
				binding.owner_ = current.owner;
				binding.owner_identity_ = current.owner->instance_identity();
				binding.state_id_ = state_id;
				binding.seat_ = seat;
				binding.row_ = row;
				if (!current.visitor(current.context, binding))
					return false;
			}
			if (!found_row)
				throw std::invalid_argument("external ordered row record has no seat rows");
			return true;
		};
		return store_.visit_ordered_records(visit_record, &visitor_context);
	}

	bool MultiwayExternalRowIndex::locate_bucket(MultiwayPublicStateId state,
		std::int32_t seat, std::uint32_t bucket, MultiwayExternalRowPage& output) const
	{
		MultiwayExternalRowMetadata metadata{};
		if (!lookup(state, seat, metadata))
			return false;
		MultiwayExternalRowBinding binding;
		binding.owner_ = this;
		binding.owner_identity_ = instance_identity_;
		binding.state_id_ = state.value;
		binding.seat_ = seat;
		binding.row_ = metadata;
		return locate_bucket(binding, bucket, output);
	}

	bool MultiwayExternalRowIndex::locate_bucket(const MultiwayExternalRowBinding& binding,
		std::uint32_t bucket, MultiwayExternalRowPage& output) const
	{
		const auto& row = binding.row_;
		if (binding.owner_ != this || binding.owner_identity_ != instance_identity_ || binding.state_id_ == 0U || binding.seat_ < 0 || binding.seat_ >= 6 || row.bucket_count == 0U || row.action_count == 0U || row.first_page_id == 0U || row.page_count == 0U || bucket >= row.bucket_count)
			return false;
		const auto page_index = bucket / page_width_;
		if (page_index >= row.page_count || page_index > std::numeric_limits<std::uint64_t>::max() - row.first_page_id)
			throw std::invalid_argument("external row metadata does not cover its bucket range");
		const auto first_bucket = static_cast<std::uint64_t>(page_index) * page_width_;
		const auto page_bucket_count = std::min<std::uint64_t>(page_width_,
			static_cast<std::uint64_t>(row.bucket_count) - first_bucket);
		output = { row.first_page_id + page_index, page_index,
			static_cast<std::uint32_t>(page_bucket_count), row.action_count };
		return true;
	}

	MultiwayPublicStateId MultiwayExternalRowBinding::public_state() const noexcept
	{
		return { state_id_ };
	}
} // namespace texas::solver::multiway
