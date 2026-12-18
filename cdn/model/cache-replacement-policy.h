#ifndef CACHE_REPLACEMENT_POLICY_H
#define CACHE_REPLACEMENT_POLICY_H

#include <cstdint>
#include <list>
#include <map>
#include <string>
#include <vector>

namespace ns3 {

class CacheReplacementPolicy
{
public:
  virtual ~CacheReplacementPolicy ();

  virtual std::string GetName () const = 0;
  virtual void SetCapacity (uint64_t capacityBytes) = 0;
  virtual uint64_t GetCapacity () const = 0;
  virtual uint64_t GetUsedSize () const = 0;
  virtual bool HasContent (uint32_t contentId) const = 0;
  virtual uint32_t GetContentSize (uint32_t contentId) const = 0;
  virtual void Touch (uint32_t contentId) = 0;
  virtual std::vector<uint32_t> Insert (uint32_t contentId, uint32_t size) = 0;
  virtual void Remove (uint32_t contentId) = 0;
};

class LruCacheReplacementPolicy : public CacheReplacementPolicy
{
public:
  LruCacheReplacementPolicy ();

  std::string GetName () const override;
  void SetCapacity (uint64_t capacityBytes) override;
  uint64_t GetCapacity () const override;
  uint64_t GetUsedSize () const override;
  bool HasContent (uint32_t contentId) const override;
  uint32_t GetContentSize (uint32_t contentId) const override;
  void Touch (uint32_t contentId) override;
  std::vector<uint32_t> Insert (uint32_t contentId, uint32_t size) override;
  void Remove (uint32_t contentId) override;

private:
  void EvictIfNeeded (std::vector<uint32_t>& evictedContents);

  uint64_t m_capacityBytes;
  uint64_t m_usedBytes;
  std::map<uint32_t, uint32_t> m_contentSizes;
  std::list<uint32_t> m_lruList;
};

} // namespace ns3

#endif // CACHE_REPLACEMENT_POLICY_H
