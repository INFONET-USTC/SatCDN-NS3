#include "content-trace-generator.h"

#include "ns3/double.h"
#include "ns3/fatal-error.h"
#include "ns3/random-variable-stream.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace ns3 {

std::vector<ContentCatalogRange>
ContentTraceGenerator::CreateRandomizedCatalog (
    const std::vector<ContentClassConfig>& contentClasses)
{
  std::vector<uint32_t> contentSizes;
  for (const auto& contentClass : contentClasses)
    {
      contentSizes.insert (contentSizes.end (),
                           contentClass.contentCount,
                           contentClass.contentSize);
    }

  Ptr<UniformRandomVariable> shuffleRv = CreateObject<UniformRandomVariable> ();
  for (uint32_t i = contentSizes.size (); i > 1; --i)
    {
      uint32_t j = shuffleRv->GetInteger (0, i - 1);
      std::swap (contentSizes[i - 1], contentSizes[j]);
    }

  std::vector<ContentCatalogRange> catalog;
  catalog.reserve (contentSizes.size ());
  for (uint32_t i = 0; i < contentSizes.size (); ++i)
    {
      uint32_t contentId = i + 1;
      catalog.push_back ({contentId, contentId, contentSizes[i]});
    }

  return catalog;
}

uint32_t
ContentTraceGenerator::GetContentSize (
    uint32_t contentId,
    const std::vector<ContentCatalogRange>& catalog)
{
  for (const auto& range : catalog)
    {
      if (contentId >= range.firstContentId && contentId <= range.lastContentId)
        {
          return range.contentSize;
        }
    }
  return 0;
}

uint32_t
ContentTraceGenerator::GetCatalogSize (const std::vector<ContentCatalogRange>& catalog)
{
  uint32_t catalogSize = 0;
  for (const auto& range : catalog)
    {
      catalogSize = std::max (catalogSize, range.lastContentId);
    }
  return catalogSize;
}

std::vector<RequestTraceRecord>
ContentTraceGenerator::LoadRequestConfig (
    const std::filesystem::path& requestConfigPath,
    const std::vector<ContentCatalogRange>& catalog,
    uint32_t userCount)
{
  std::ifstream in (requestConfigPath);
  NS_ABORT_MSG_IF (!in.is_open (), "Cannot open request config: " << requestConfigPath);

  std::vector<RequestTraceRecord> requests;
  std::string line;
  uint32_t lineNumber = 0;
  while (std::getline (in, line))
    {
      ++lineNumber;
      std::string trimmed = line;
      auto commentPos = trimmed.find ('#');
      if (commentPos != std::string::npos)
        {
          trimmed = trimmed.substr (0, commentPos);
        }

      std::istringstream iss (trimmed);
      RequestTraceRecord request;
      if (!(iss >> request.userId >> request.requestTime >> request.contentId))
        {
          continue;
        }

      NS_ABORT_MSG_IF (request.userId >= userCount,
                       "Invalid userId at " << requestConfigPath << ":" << lineNumber);
      NS_ABORT_MSG_IF (request.requestTime < 0.0,
                       "Negative requestTime at " << requestConfigPath << ":" << lineNumber);
      NS_ABORT_MSG_IF (GetContentSize (request.contentId, catalog) == 0,
                       "Invalid contentId at " << requestConfigPath << ":" << lineNumber);

      requests.push_back (request);
    }

  std::sort (requests.begin (),
             requests.end (),
             [] (const RequestTraceRecord& lhs, const RequestTraceRecord& rhs) {
               if (lhs.requestTime == rhs.requestTime)
                 {
                   return lhs.userId < rhs.userId;
                 }
               return lhs.requestTime < rhs.requestTime;
             });

  return requests;
}

std::vector<RequestTraceRecord>
ContentTraceGenerator::GenerateRequests (
    double requestDuration,
    const PopularityTraceModel& popularity,
    const std::vector<uint32_t>& userRegions,
    const std::vector<double>& requestRatesPerUser)
{
  std::vector<RequestTraceRecord> requests;

  for (uint32_t userId = 0; userId < requestRatesPerUser.size (); ++userId)
    {
      uint32_t requestCount =
          static_cast<uint32_t> (requestRatesPerUser[userId] * requestDuration + 0.5);
      if (requestCount == 0 || requestRatesPerUser[userId] <= 0.0)
        {
          continue;
        }

      double requestInterval = 1.0 / requestRatesPerUser[userId];
      Ptr<UniformRandomVariable> firstRequestTimeRv = CreateObject<UniformRandomVariable> ();
      Ptr<UniformRandomVariable> requestRv = CreateObject<UniformRandomVariable> ();
      double firstRequestTime = firstRequestTimeRv->GetValue (0.0, requestInterval);
      uint32_t regionId = userId < userRegions.size () ? userRegions[userId] : userId;

      for (uint32_t i = 0; i < requestCount; ++i)
        {
          double t = firstRequestTime + i * requestInterval;
          if (t >= requestDuration)
            {
              break;
            }

          uint32_t contentId = popularity.SampleContentId (t, regionId, requestRv);
          if (contentId != 0)
            {
              requests.push_back ({userId, t, contentId});
            }
        }
    }

  std::sort (requests.begin (),
             requests.end (),
             [] (const RequestTraceRecord& lhs, const RequestTraceRecord& rhs) {
               if (lhs.requestTime == rhs.requestTime)
                 {
                   return lhs.userId < rhs.userId;
                 }
               return lhs.requestTime < rhs.requestTime;
             });

  return requests;
}

void
ContentTraceGenerator::WriteRequestConfig (
    const std::filesystem::path& requestConfigPath,
    double requestDuration,
    const std::vector<double>& requestRatesPerUser,
    const std::vector<RequestTraceRecord>& requests)
{
  if (!requestConfigPath.parent_path ().empty ())
    {
      std::filesystem::create_directories (requestConfigPath.parent_path ());
    }

  std::ofstream out (requestConfigPath);
  out << "# userId requestTime contentId\n";
  out << "# requestDuration=" << requestDuration
      << "s, time=fixed interval after random first request, "
         "content=symmetric Zipf popularity vector\n";
  out << "# rates:";
  for (uint32_t userId = 0; userId < requestRatesPerUser.size (); ++userId)
    {
      out << " user" << userId << "=" << requestRatesPerUser[userId] << "req/s";
    }
  out << "\n";
  out << std::fixed << std::setprecision (9);
  for (const auto& request : requests)
    {
      out << request.userId << " " << request.requestTime << " " << request.contentId << "\n";
    }
}

} // namespace ns3
