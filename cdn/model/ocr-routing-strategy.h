#ifndef OCR_ROUTING_STRATEGY_H
#define OCR_ROUTING_STRATEGY_H

#include "ns3/inet-socket-address.h"
#include "ns3/ipv4-address.h"

#include <cstdint>
#include <map>
#include <vector>

namespace ns3 {

/** MEO popularity-table snapshot and OCR potential-gain decision. */
class OcrRoutingStrategy
{
public:
  struct RouteMetric
  {
    double cacheHitDelaySeconds = 0.0;
    double cacheMissDelaySeconds = 0.0;
    double originDelaySeconds = 0.0;
  };

  struct Decision
  {
    bool useCache = false;
    InetSocketAddress cache {Ipv4Address::GetZero (), 0};
    double predictedHitProbability = 0.0;
    double potentialGainSeconds = 0.0;
  };

  void UpdatePopularityTable (InetSocketAddress cache,
                              const std::map<uint32_t, uint32_t>& cachedContents,
                              const std::vector<double>& popularity,
                              double requestRatePerSecond,
                              double snapshotTimeSeconds);
  void SetRouteMetric (InetSocketAddress cache, const RouteMetric& metric);
  Decision Select (uint32_t contentId, double nowSeconds) const;
  double PredictCacheProbability (InetSocketAddress cache,
                                  uint32_t contentId,
                                  double nowSeconds) const;

private:
  struct PopularityTable
  {
    std::map<uint32_t, uint32_t> cachedContents;
    std::vector<double> popularity;
    double requestRatePerSecond = 0.0;
    double snapshotTimeSeconds = 0.0;
  };

  std::map<InetSocketAddress, PopularityTable> m_tables;
  std::map<InetSocketAddress, RouteMetric> m_routeMetrics;
};

} // namespace ns3

#endif // OCR_ROUTING_STRATEGY_H
