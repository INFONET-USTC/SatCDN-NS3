#ifndef CONTENT_TRACE_GENERATOR_H
#define CONTENT_TRACE_GENERATOR_H

#include "popularity-trace.h"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace ns3 {

struct ContentClassConfig
{
  uint32_t contentCount;
  uint32_t contentSize;
};

struct ContentCatalogRange
{
  uint32_t firstContentId;
  uint32_t lastContentId;
  uint32_t contentSize;
};

struct RequestTraceRecord
{
  uint32_t userId;
  double requestTime;
  uint32_t contentId;
};

class ContentTraceGenerator
{
public:
  static std::vector<ContentCatalogRange> CreateRandomizedCatalog (
      const std::vector<ContentClassConfig>& contentClasses);

  static uint32_t GetContentSize (uint32_t contentId,
                                  const std::vector<ContentCatalogRange>& catalog);
  static uint32_t GetCatalogSize (const std::vector<ContentCatalogRange>& catalog);

  static std::vector<RequestTraceRecord> LoadRequestConfig (
      const std::filesystem::path& requestConfigPath,
      const std::vector<ContentCatalogRange>& catalog,
      uint32_t userCount);

  static std::vector<RequestTraceRecord> GenerateRequests (
      double requestDuration,
      const PopularityTraceModel& popularity,
      const std::vector<uint32_t>& userRegions,
      const std::vector<double>& requestRatesPerUser);

  static void WriteRequestConfig (const std::filesystem::path& requestConfigPath,
                                  double requestDuration,
                                  const std::vector<double>& requestRatesPerUser,
                                  const std::vector<RequestTraceRecord>& requests);
};

} // namespace ns3

#endif // CONTENT_TRACE_GENERATOR_H
