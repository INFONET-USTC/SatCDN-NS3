#ifndef CACHE_RESOLUTION_OBSERVATION_H
#define CACHE_RESOLUTION_OBSERVATION_H

#include <cstdint>

namespace ns3 {

// Passive ground-truth snapshot taken when DNS processes a query. Never used
// by the resolver or client to choose a service endpoint.
struct CacheResolutionObservation
{
  bool observed = false;
  double resolutionTimeSeconds = 0;
  uint32_t actualReplicas = 0;
  uint32_t directoryReplicas = 0;
  uint32_t liveDirectoryReplicas = 0;
  uint32_t selectedCaches = 0;
  uint32_t selectedLiveCaches = 0;
  uint32_t selectedStaleDirectoryCaches = 0;
  bool directoryMissToOrigin = false;
};

enum class CacheMissReason
{
  Hit, Unobserved, NoReplica, UnreportedLiveCopy, StaleSelectedEntry, Other
};

inline CacheMissReason
ClassifyCacheMiss (bool cacheHit, const CacheResolutionObservation& observation)
{
  if (cacheHit) return CacheMissReason::Hit;
  if (!observation.observed) return CacheMissReason::Unobserved;
  if (observation.actualReplicas == 0) return CacheMissReason::NoReplica;
  // A live candidate was already selected. Later eviction, loss or a timeout
  // cannot be attributed to a directory omission at the DNS decision time.
  if (observation.selectedLiveCaches > 0) return CacheMissReason::Other;
  if (observation.liveDirectoryReplicas == 0 &&
      (observation.directoryMissToOrigin || observation.selectedStaleDirectoryCaches > 0))
    return CacheMissReason::UnreportedLiveCopy;
  if (observation.liveDirectoryReplicas > 0 && observation.selectedStaleDirectoryCaches > 0)
    return CacheMissReason::StaleSelectedEntry;
  return CacheMissReason::Other;
}

inline const char*
CacheMissReasonName (CacheMissReason reason)
{
  switch (reason)
    {
    case CacheMissReason::Hit: return "cache_hit";
    case CacheMissReason::Unobserved: return "unobserved";
    case CacheMissReason::NoReplica: return "no_replica_at_dns";
    case CacheMissReason::UnreportedLiveCopy: return "unreported_live_copy";
    case CacheMissReason::StaleSelectedEntry: return "stale_selected_entry";
    default: return "other_miss";
    }
}

struct CacheMissNotificationStats
{
  uint64_t completedRequests = 0;
  uint64_t completedMisses = 0;
  uint64_t observedCompletedRequests = 0;
  uint64_t observedCompletedMisses = 0;
  uint64_t notificationRelatedMisses = 0;
  uint64_t unreportedLiveCopyMisses = 0;
  uint64_t staleSelectionMisses = 0;
  uint64_t noReplicaMisses = 0;
  uint64_t otherMisses = 0;
  uint64_t unobservedMisses = 0;
  uint64_t missesWithStaleSelectedEntries = 0;
  uint64_t originConnectionAttempts = 0;
  uint64_t originAliasReplies = 0;
  uint64_t duplicateOriginAttemptRequests = 0;
  uint64_t cacheMissResponses = 0;
  uint64_t cacheCandidateTimeouts = 0;
};

} // namespace ns3

#endif
