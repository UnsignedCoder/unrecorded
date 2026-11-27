#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace unsignedhx {
    /**
     * @brief Keyed list diff: the removes, moves and inserts that turn one ordered list into
     *        another, for list models that animate a refresh instead of resetting (ADR-0180).
     *
     * Rows are matched by key. A key may repeat (the same video twice in a playlist): the k-th
     * old occurrence matches the k-th new one, so duplicates move and vanish like any other
     * row. The rows that stay put are a longest increasing subsequence of the kept rows' new
     * positions, so a single row dragged from the top to the bottom is one move, not N.
     *
     * The plan is a list of operations applied in order to the old list:
     * 1. **Remove** runs, back to front, in old-list coordinates (so earlier indices stay valid).
     * 2. **Move** and **Insert** steps, placed from the end of the new list backwards, each in
     *    the coordinates of the list as it is at that step.
     * After the last operation the list's keys equal the new list's keys, in order.
     *
     * Pure and allocation-light: O(n log n) to match and find the stable rows, plus O(n) per
     * move or insert step (each step looks up one position). A plan that would need more than
     * MaxOps operations stops early with bTooMany set: the caller resets instead (animating a
     * shuffle of 5,000 rows helps nobody).
     *
     * @note Header-only so the Qt app can key it by QString and the engine by std::string. No Qt.
     * @see docs/ui/QT_UI.md (Cached pages and animated refreshes)
     */
    namespace ListDiff {
        /** @brief One step of a plan. */
        struct Op {
            /** What the step does. */
            enum class Kind : std::uint8_t {
                /** Remove Count rows starting at At. */
                Remove,
                /** Move the row at At so that it ends up at index To (QList::move semantics). */
                Move,
                /** Insert Count rows at At: the new list's rows NewIndex .. NewIndex + Count - 1. */
                Insert,
            };
            /** The step's kind. */
            Kind Type = Kind::Remove;
            /** First affected row in the current list. */
            int At = 0;
            /** Rows removed or inserted (1 for a move). */
            int Count = 1;
            /** Move: the row's index after the move. */
            int To = 0;
            /** Insert: first row of the new list that is inserted. */
            int NewIndex = 0;
        };

        /** @brief The steps from an old list to a new one, plus the row matching. */
        struct Plan {
            /** Steps in application order. Incomplete when bTooMany is set. */
            std::vector<Op> Ops;
            /** For each new row, the old row it matched, or -1 if it is new. */
            std::vector<int> OldIndexOf;
            /** The plan needed more than MaxOps steps and stopped: reset instead. */
            bool bTooMany = false;
            /** Rows removed, moved and inserted (counted over the whole plan unless bTooMany). */
            int Removed = 0;
            /** Rows moved. */
            int Moved = 0;
            /** Rows inserted. */
            int Inserted = 0;

            /** @brief True if nothing is removed, moved or inserted (the order is unchanged). */
            bool IsIdentity() const { return !bTooMany && Ops.empty(); }
        };

        /**
         * @brief Computes the plan from Old to New.
         * @param Old Keys of the rows shown now, in order.
         * @param New Keys of the rows to show, in order.
         * @param MaxOps Most steps before giving up with bTooMany (removal and insertion runs count once).
         * @return The plan.
         */
        template <typename Key, typename Hash = std::hash<Key>, typename Equal = std::equal_to<Key>>
        Plan Compute(std::span<const Key> Old, std::span<const Key> New, const std::size_t MaxOps = std::numeric_limits<std::size_t>::max()) {
            Plan Out;
            const int OldCount = static_cast<int>(Old.size());
            const int NewCount = static_cast<int>(New.size());
            Out.OldIndexOf.assign(static_cast<std::size_t>(NewCount), -1);

            // 1. Match: the k-th old occurrence of a key takes the k-th new occurrence.
            // A flat open-addressing table of new-row indices (no node per key), each slot the
            // first unmatched occurrence of its key; later occurrences chain through NextSame.
            std::size_t Capacity = 16;
            while (Capacity < static_cast<std::size_t>(NewCount) * 2) {
                Capacity *= 2;
            }
            const std::size_t Mask = Capacity - 1;
            std::vector<int> Table(Capacity, -1);     // slot -> head new index (or -2 once a key is used up)
            std::vector<int> SlotKey(Capacity, -1);   // slot -> a new index holding that key (for comparing)
            std::vector<std::size_t> NewHash(static_cast<std::size_t>(NewCount));
            std::vector<int> NextSame(static_cast<std::size_t>(NewCount), -1);
            const auto Find = [&](const Key& K, const std::size_t H) {
                std::size_t Slot = H & Mask;
                while (SlotKey[Slot] >= 0) {
                    const int Holder = SlotKey[Slot];
                    if (NewHash[static_cast<std::size_t>(Holder)] == H && Equal{}(New[static_cast<std::size_t>(Holder)], K)) {
                        return Slot;
                    }
                    Slot = (Slot + 1) & Mask;
                }
                return Slot; // empty slot: not present
            };
            for (int I = NewCount - 1; I >= 0; --I) {
                const Key& K = New[static_cast<std::size_t>(I)];
                const std::size_t H = Hash{}(K);
                NewHash[static_cast<std::size_t>(I)] = H;
                const std::size_t Slot = Find(K, H);
                if (SlotKey[Slot] >= 0) {
                    NextSame[static_cast<std::size_t>(I)] = Table[Slot];
                }
                SlotKey[Slot] = I;
                Table[Slot] = I;
            }
            std::vector<int> NewIndexOf(static_cast<std::size_t>(OldCount), -1);
            for (int I = 0; I < OldCount; ++I) {
                const Key& K = Old[static_cast<std::size_t>(I)];
                const std::size_t Slot = Find(K, Hash{}(K));
                if (SlotKey[Slot] < 0 || Table[Slot] < 0) {
                    continue; // not in the new list, or every new occurrence is taken
                }
                const int Target = Table[Slot];
                Table[Slot] = NextSame[static_cast<std::size_t>(Target)];
                NewIndexOf[static_cast<std::size_t>(I)] = Target;
                Out.OldIndexOf[static_cast<std::size_t>(Target)] = I;
            }

            const auto Push = [&Out, MaxOps](const Op& Step) {
                if (Out.Ops.size() >= MaxOps) {
                    Out.bTooMany = true;
                    return false;
                }
                Out.Ops.push_back(Step);
                return true;
            };

            // 2. Removal runs, back to front.
            for (int I = OldCount - 1; I >= 0;) {
                if (NewIndexOf[static_cast<std::size_t>(I)] >= 0) {
                    --I;
                    continue;
                }
                int First = I;
                while (First > 0 && NewIndexOf[static_cast<std::size_t>(First - 1)] < 0) {
                    --First;
                }
                Out.Removed += I - First + 1;
                if (!Push(Op{.Type = Op::Kind::Remove, .At = First, .Count = I - First + 1})) {
                    return Out;
                }
                I = First - 1;
            }

            // What is left, as new-list indices in old order (all distinct).
            std::vector<int> Current;
            Current.reserve(static_cast<std::size_t>(NewCount));
            for (const int Target : NewIndexOf) {
                if (Target >= 0) {
                    Current.push_back(Target);
                }
            }

            // 3. The rows that stay: a longest increasing subsequence of Current (patience sort).
            std::vector<bool> bStays(static_cast<std::size_t>(NewCount), false);
            {
                std::vector<int> TailValue;  // smallest tail value of an increasing run of each length
                std::vector<int> TailAt;     // position in Current of that tail
                std::vector<int> Parent(Current.size(), -1);
                for (int P = 0; P < static_cast<int>(Current.size()); ++P) {
                    const int Value = Current[static_cast<std::size_t>(P)];
                    const auto Slot = std::lower_bound(TailValue.begin(), TailValue.end(), Value);
                    const std::size_t Length = static_cast<std::size_t>(Slot - TailValue.begin());
                    Parent[static_cast<std::size_t>(P)] = Length > 0 ? TailAt[Length - 1] : -1;
                    if (Slot == TailValue.end()) {
                        TailValue.push_back(Value);
                        TailAt.push_back(P);
                    } else {
                        *Slot = Value;
                        TailAt[Length] = P;
                    }
                }
                for (int P = TailAt.empty() ? -1 : TailAt.back(); P >= 0; P = Parent[static_cast<std::size_t>(P)]) {
                    bStays[static_cast<std::size_t>(Current[static_cast<std::size_t>(P)])] = true;
                }
            }

            // 4. From the back of the new list: every row that isn't staying goes right before
            //    its successor (or to the end). Positions are looked up only for rows that move.
            const auto PositionOf = [&Current](const int Value) {
                return static_cast<int>(std::find(Current.begin(), Current.end(), Value) - Current.begin());
            };
            for (int I = NewCount - 1; I >= 0; --I) {
                const bool bNew = Out.OldIndexOf[static_cast<std::size_t>(I)] < 0;
                if (!bNew && bStays[static_cast<std::size_t>(I)]) {
                    continue;
                }
                const int Anchor = I == NewCount - 1 ? static_cast<int>(Current.size()) : PositionOf(I + 1);
                if (bNew) {
                    ++Out.Inserted;
                    // Consecutive new rows land in one run (the last step put I + 1 at Anchor).
                    if (!Out.Ops.empty() && Out.Ops.back().Type == Op::Kind::Insert && Out.Ops.back().At == Anchor && Out.Ops.back().NewIndex == I + 1) {
                        --Out.Ops.back().NewIndex;
                        ++Out.Ops.back().Count;
                    } else if (!Push(Op{.Type = Op::Kind::Insert, .At = Anchor, .Count = 1, .NewIndex = I})) {
                        return Out;
                    }
                    Current.insert(Current.begin() + Anchor, I);
                    continue;
                }
                const int From = PositionOf(I);
                const int To = From < Anchor ? Anchor - 1 : Anchor;
                if (From == To) {
                    continue;
                }
                ++Out.Moved;
                if (!Push(Op{.Type = Op::Kind::Move, .At = From, .Count = 1, .To = To})) {
                    return Out;
                }
                Current.erase(Current.begin() + From);
                Current.insert(Current.begin() + To, I);
            }
            return Out;
        }

        /**
         * @brief Applies a complete plan to a copy of the old keys (tests, and callers that
         *        mirror a model's rows). Insert steps take their rows from New.
         * @param Rows The old rows; becomes the new rows.
         * @param Steps A plan computed from Rows to New (not bTooMany).
         * @param New The new rows.
         */
        template <typename Row>
        void Apply(std::vector<Row>& Rows, const Plan& Steps, std::span<const Row> New) {
            for (const Op& S : Steps.Ops) {
                switch (S.Type) {
                    case Op::Kind::Remove:
                        Rows.erase(Rows.begin() + S.At, Rows.begin() + S.At + S.Count);
                        break;
                    case Op::Kind::Move: {
                        Row Moving = std::move(Rows[static_cast<std::size_t>(S.At)]);
                        Rows.erase(Rows.begin() + S.At);
                        Rows.insert(Rows.begin() + S.To, std::move(Moving));
                        break;
                    }
                    case Op::Kind::Insert:
                        Rows.insert(Rows.begin() + S.At, New.begin() + S.NewIndex, New.begin() + S.NewIndex + S.Count);
                        break;
                }
            }
        }
    } // namespace ListDiff
} // namespace unsignedhx
