/*
 * A tee on the bitstream, between the source and the decoder.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <algorithm>

#include "au_tee.h"

void AuTee::publish(unsigned ch, const std::shared_ptr<const AccessUnit> &au)
{
	if (ch >= kAuTeeMaxChannels)
		return;

	/* Held across on_au() so a sink cannot be destroyed mid-call. That is
	 * safe only because on_au() is a queue push and never blocks. */
	std::lock_guard<std::mutex> g(lock_);
	for (AuSink *s : sinks_[ch])
		s->on_au(au);
}

void AuTee::publish_meta(unsigned ch,
			 const std::shared_ptr<const std::string> &json)
{
	if (ch >= kAuTeeMaxChannels)
		return;

	std::lock_guard<std::mutex> g(lock_);
	for (AuSink *s : sinks_[ch])
		s->on_meta(json);
}

void AuTee::subscribe(unsigned ch, AuSink *sink)
{
	if (ch >= kAuTeeMaxChannels || !sink)
		return;

	std::lock_guard<std::mutex> g(lock_);
	auto &v = sinks_[ch];
	if (std::find(v.begin(), v.end(), sink) == v.end())
		v.push_back(sink);
	refresh_mask();
}

void AuTee::unsubscribe(unsigned ch, AuSink *sink)
{
	if (ch >= kAuTeeMaxChannels)
		return;

	std::lock_guard<std::mutex> g(lock_);
	auto &v = sinks_[ch];
	v.erase(std::remove(v.begin(), v.end(), sink), v.end());
	refresh_mask();
}

/* Caller holds lock_. Publishing the mask last means wanted() can briefly
 * say yes to a channel whose last sink just left; the publish that follows
 * finds an empty list and costs one copy, which is the harmless direction. */
void AuTee::refresh_mask()
{
	uint32_t m = 0;

	for (unsigned i = 0; i < kAuTeeMaxChannels; i++)
		if (!sinks_[i].empty())
			m |= 1u << i;
	mask_.store(m, std::memory_order_relaxed);
}
