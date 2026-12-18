#include "ocr-routing-strategy.h"

#include <algorithm>
#include <cmath>

namespace ns3 {

void
OcrRoutingStrategy::UpdatePopularityTable (InetSocketAddress cache,
                                           const std::map<uint32_t, uint32_t>& cachedContents,
                                           const std::vector<double>& popularity,
                                           double requestRatePerSecond,
                                           double snapshotTimeSeconds)
{
  PopularityTable& table = m_tables[cache];
  table.cachedContents = cachedContents;
  table.popularity = popularity;
  table.requestRatePerSecond = std::max (0.0, requestRatePerSecond);
  table.snapshotTimeSeconds = snapshotTimeSeconds;
}

void
OcrRoutingStrategy::SetRouteMetric (InetSocketAddress cache, const RouteMetric& metric)
{
  m_routeMetrics[cache] = metric;
}

double
OcrRoutingStrategy::PredictCacheProbability (InetSocketAddress cache,
                                              uint32_t contentId,
                                              double nowSeconds) const
{
  auto tableIt = m_tables.find (cache);
  if (tableIt == m_tables.end () ||
      tableIt->second.cachedContents.find (contentId) == tableIt->second.cachedContents.end ())
    {
      return 0.0;
    }

  const PopularityTable& table = tableIt->second;
  if (contentId == 0 || contentId > table.popularity.size () || table.cachedContents.empty ())
    {
      return 0.0;
    }

  const double elapsed = std::max (0.0, nowSeconds - table.snapshotTimeSeconds);
  const double lambda = table.requestRatePerSecond * table.popularity[contentId - 1];
  const double noRefreshProbability = std::exp (-lambda * elapsed);

  // LRU retention approximation of OCR Eq. (16)--(17).  Crucially, it uses
  // only the MEO snapshot and popularity table, never real-time cache state.
  double expectedNewDistinctObjects = 0.0;
  for (uint32_t otherId = 1; otherId <= table.popularity.size (); ++otherId)
    {
      if (otherId == contentId ||
          table.cachedContents.find (otherId) != table.cachedContents.end ())
        {
          continue;
        }
      const double otherLambda = table.requestRatePerSecond * table.popularity[otherId - 1];
      expectedNewDistinctObjects += 1.0 - std::exp (-otherLambda * elapsed);
    }
  const double evictionPressure = std::clamp (
      expectedNewDistinctObjects / std::max (1.0, static_cast<double> (table.cachedContents.size ())),
      0.0,
      1.0);
  return std::clamp (1.0 - noRefreshProbability * evictionPressure, 0.0, 1.0);
}

OcrRoutingStrategy::Decision
OcrRoutingStrategy::Select (uint32_t contentId, double nowSeconds) const
{
  Decision best;
  for (const auto& entry : m_tables)
    {
      auto metricIt = m_routeMetrics.find (entry.first);
      if (metricIt == m_routeMetrics.end ())
        {
          continue;
        }
      const RouteMetric& metric = metricIt->second;
      const double hitProbability = PredictCacheProbability (entry.first, contentId, nowSeconds);
      const double gain = hitProbability * (metric.originDelaySeconds - metric.cacheHitDelaySeconds) -
                          (1.0 - hitProbability) * metric.cacheMissDelaySeconds;
      if (gain > best.potentialGainSeconds)
        {
          best.useCache = true;
          best.cache = entry.first;
          best.predictedHitProbability = hitProbability;
          best.potentialGainSeconds = gain;
        }
    }
  return best;
}

} // namespace ns3
