#include "cache-replacement-policy.h"

namespace ns3 {

CacheReplacementPolicy::~CacheReplacementPolicy ()
{
}

LruCacheReplacementPolicy::LruCacheReplacementPolicy ()
  : m_capacityBytes (0),
    m_usedBytes (0)
{
}

std::string
LruCacheReplacementPolicy::GetName () const
{
  return "LRU";
}

void
LruCacheReplacementPolicy::SetCapacity (uint64_t capacityBytes)
{
  m_capacityBytes = capacityBytes;
  std::vector<uint32_t> evictedContents;
  EvictIfNeeded (evictedContents);
}

uint64_t
LruCacheReplacementPolicy::GetCapacity () const
{
  return m_capacityBytes;
}

uint64_t
LruCacheReplacementPolicy::GetUsedSize () const
{
  return m_usedBytes;
}

bool
LruCacheReplacementPolicy::HasContent (uint32_t contentId) const
{
  return m_contentSizes.find (contentId) != m_contentSizes.end ();
}

uint32_t
LruCacheReplacementPolicy::GetContentSize (uint32_t contentId) const
{
  auto it = m_contentSizes.find (contentId);
  return it == m_contentSizes.end () ? 0 : it->second;
}

void
LruCacheReplacementPolicy::Touch (uint32_t contentId)
{
  if (!HasContent (contentId))
    {
      return;
    }

  m_lruList.remove (contentId);
  m_lruList.push_front (contentId);
}

std::vector<uint32_t>
LruCacheReplacementPolicy::Insert (uint32_t contentId, uint32_t size)
{
  std::vector<uint32_t> evictedContents;

  if (size > m_capacityBytes)
    {
      return evictedContents;
    }

  auto old = m_contentSizes.find (contentId);
  if (old != m_contentSizes.end ())
    {
      m_usedBytes -= old->second;
      m_lruList.remove (contentId);
    }

  m_contentSizes[contentId] = size;
  m_lruList.push_front (contentId);
  m_usedBytes += size;

  EvictIfNeeded (evictedContents);
  return evictedContents;
}

void
LruCacheReplacementPolicy::Remove (uint32_t contentId)
{
  auto it = m_contentSizes.find (contentId);
  if (it == m_contentSizes.end ())
    {
      return;
    }

  m_usedBytes -= it->second;
  m_contentSizes.erase (it);
  m_lruList.remove (contentId);
}

void
LruCacheReplacementPolicy::EvictIfNeeded (std::vector<uint32_t>& evictedContents)
{
  while (m_usedBytes > m_capacityBytes && !m_lruList.empty ())
    {
      uint32_t evictId = m_lruList.back ();
      m_lruList.pop_back ();

      auto it = m_contentSizes.find (evictId);
      if (it == m_contentSizes.end ())
        {
          continue;
        }

      m_usedBytes -= it->second;
      m_contentSizes.erase (it);
      evictedContents.push_back (evictId);
    }
}

} // namespace ns3
