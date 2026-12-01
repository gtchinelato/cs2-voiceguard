#pragma once

#include <algorithm>

namespace voiceguard {

// Classic token bucket: refills at `rate` tokens/s up to `burst`; starts full.
class TokenBucket
{
public:
	bool CanTake(double cost, double rate, double burst, double now)
	{
		if (!m_Initialized)
		{
			m_Tokens = burst;
			m_Last = now;
			m_Initialized = true;
		}
		else if (now > m_Last)
		{
			m_Tokens = std::min(burst, m_Tokens + (now - m_Last) * rate);
			m_Last = now;
		}
		return m_Tokens >= cost;
	}

	void Take(double cost) { m_Tokens -= cost; }
	void Reset() { *this = TokenBucket{}; }

private:
	bool m_Initialized = false;
	double m_Tokens = 0.0;
	double m_Last = 0.0;
};

} // namespace voiceguard
