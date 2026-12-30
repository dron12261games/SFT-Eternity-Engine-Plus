// Helpers for the opt-in timed PowerStrength semantics.
#ifndef P_STRENGTH_H__
#define P_STRENGTH_H__

#include <cstdint>
#include <climits>

inline int P_StrengthDuration(int seconds, int count, int ticrate)
{
	if(seconds <= 0 || count <= 0 || ticrate <= 0)
		return 0;
	return int64_t(seconds) > INT32_MAX / ticrate / int64_t(count) ?
			   INT32_MAX : int(int64_t(seconds) * count * ticrate);
}

inline int P_StrengthAdd(int current, int duration)
{
	const int64_t sum = int64_t(current) + duration;
	return sum > INT32_MAX ? INT32_MAX : int(sum);
}

inline int P_StrengthFadeTick(int age)
{
	return age > 0 && age < 12 * 64 ? age + 1 : age;
}

#endif
