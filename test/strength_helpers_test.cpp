#include "../source/p_strength.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <climits>

int main()
{
	assert(P_StrengthDuration(1, 1, 35) == 35);
	assert(P_StrengthDuration(10, 3, 35) == 1050);
	assert(P_StrengthDuration(0, 1, 35) == 0);
	assert(P_StrengthDuration(-1, 1, 35) == 0);
	assert(P_StrengthDuration(1, 0, 35) == 0);
	assert(P_StrengthDuration(INT_MAX, INT_MAX, 35) == INT_MAX);
	assert(P_StrengthAdd(35, 70) == 105);
	assert(P_StrengthAdd(INT_MAX - 1, 35) == INT_MAX);
	assert(P_StrengthFadeTick(0) == 0);
	assert(P_StrengthFadeTick(1) == 2);
	assert(P_StrengthFadeTick(767) == 768);
	assert(P_StrengthFadeTick(768) == 768);
}
