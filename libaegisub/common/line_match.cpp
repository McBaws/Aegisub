// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// Aegisub Project http://www.aegisub.org/

#include "libaegisub/line_match.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <unordered_map>

namespace {
/// How much of the longer line the start and end of the lines have in common
double similarity(std::string const& a, std::string const& b) {
	size_t shorter = std::min(a.size(), b.size());
	size_t longer = std::max(a.size(), b.size());
	if (!longer) return 1;
	size_t start = std::mismatch(a.begin(), a.begin() + shorter, b.begin()).first - a.begin();
	size_t end = std::mismatch(a.rbegin(), a.rbegin() + (shorter - start), b.rbegin()).first - a.rbegin();
	return double(start + end) / longer;
}

class Matcher {
	std::vector<std::string> const& from;
	std::vector<std::string> const& to;
	std::vector<int> result;
	std::vector<bool> used;

	void Match(size_t from_row, size_t to_row) {
		result[to_row] = (int)from_row;
		used[from_row] = true;
	}

	/// Match lines which are identical, given that the first and last lines aren't
	void MatchIdentical(size_t start, size_t from_end, size_t to_end) {
		struct Rows { std::vector<size_t> from; size_t to_count = 0; };
		std::unordered_map<std::string_view, Rows> lines;
		for (size_t i = start; i < from_end; ++i)
			lines[from[i]].from.push_back(i);
		for (size_t i = start; i < to_end; ++i) {
			auto it = lines.find(to[i]);
			if (it != lines.end()) ++it->second.to_count;
		}

		// Lines which only exist once tell how far the lines around them moved
		for (size_t i = start; i < to_end; ++i) {
			auto it = lines.find(to[i]);
			if (it != lines.end() && it->second.from.size() == 1 && it->second.to_count == 1)
				Match(it->second.from[0], i);
		}

		std::vector<long long> next_offset(to_end - start);
		long long offset = (long long)from_end - (long long)to_end;
		for (size_t i = to_end; i-- > start; ) {
			if (result[i] >= 0) offset = result[i] - (long long)i;
			next_offset[i - start] = offset;
		}

		offset = 0;
		for (size_t i = start; i < to_end; ++i) {
			if (result[i] < 0) {
				auto it = lines.find(to[i]);
				if (it == lines.end()) continue;

				long long best = -1, best_distance = 0;
				for (auto row : it->second.from) {
					if (used[row]) continue;
					auto shift = (long long)row - (long long)i;
					auto distance = std::min(std::llabs(shift - offset), std::llabs(shift - next_offset[i - start]));
					if (best < 0 || distance < best_distance) {
						best = row;
						best_distance = distance;
					}
				}
				if (best < 0) continue;
				Match(best, i);
			}
			offset = result[i] - (long long)i;
		}
	}

	/// Match changed lines which are between the same two lines in both versions
	void MatchChanged(size_t from_start, size_t from_end, size_t to_start, size_t to_end) {
		size_t from_count = from_end - from_start, to_count = to_end - to_start;
		if (from_count == to_count) {
			for (size_t i = 0; i < to_count; ++i)
				Match(from_start + i, to_start + i);
			return;
		}
		if (!from_count || !to_count || from_count > 250000 / to_count) return;

		// Find the pairs in the same order which are the most similar in total
		std::vector<double> similar(from_count * to_count);
		std::vector<double> best((from_count + 1) * (to_count + 1));
		auto at = [&](size_t f, size_t t) -> double& { return best[f * (to_count + 1) + t]; };
		for (size_t f = from_count; f-- > 0; ) {
			for (size_t t = to_count; t-- > 0; ) {
				double s = similarity(from[from_start + f], to[to_start + t]);
				similar[f * to_count + t] = s;
				at(f, t) = std::max({at(f + 1, t), at(f, t + 1), s >= .5 ? s + at(f + 1, t + 1) : 0});
			}
		}
		for (size_t f = 0, t = 0; f < from_count && t < to_count; ) {
			double s = similar[f * to_count + t];
			if (s >= .5 && at(f, t) == s + at(f + 1, t + 1))
				Match(from_start + f++, to_start + t++);
			else if (at(f, t) == at(f + 1, t))
				++f;
			else
				++t;
		}
	}

public:
	Matcher(std::vector<std::string> const& from, std::vector<std::string> const& to)
	: from(from), to(to), result(to.size(), -1), used(from.size()) { }

	std::vector<int> Run() {
		size_t start = 0, from_end = from.size(), to_end = to.size();
		for (; start < from_end && start < to_end && from[start] == to[start]; ++start)
			Match(start, start);
		for (; from_end > start && to_end > start && from[from_end - 1] == to[to_end - 1]; --from_end, --to_end)
			Match(from_end - 1, to_end - 1);

		MatchIdentical(start, from_end, to_end);

		for (size_t i = start; i < to_end; ) {
			if (result[i] >= 0) {
				++i;
				continue;
			}

			size_t end = i;
			while (end < to_end && result[end] < 0) ++end;

			// Start of the lines before the next match, or after the previous
			// one if the lines around the change were moved
			size_t first = i ? result[i - 1] + 1 : 0;
			size_t last = first;
			while (last < from.size() && !used[last]) ++last;
			MatchChanged(first, last, i, end);
			i = end;
		}
		return std::move(result);
	}
};
}

namespace agi {
std::vector<int> MatchLines(std::vector<std::string> const& from, std::vector<std::string> const& to) {
	return Matcher(from, to).Run();
}
}
