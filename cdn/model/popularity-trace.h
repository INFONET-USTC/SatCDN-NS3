#ifndef POPULARITY_TRACE_H
#define POPULARITY_TRACE_H

#include "ns3/ptr.h"
#include "ns3/random-variable-stream.h"

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace ns3 {

struct PopularityTraceConfig
{
  uint32_t catalogSize = 1;
  double zipfAlpha = 1.0;
  double updateIntervalSeconds = 7.5;
  uint32_t centerShift = 2;
  uint32_t baseCenter = 1;
};

class PopularityTraceModel
{
public:
  PopularityTraceModel ();
  explicit PopularityTraceModel (const PopularityTraceConfig& config);

  void SetConfig (const PopularityTraceConfig& config);
  const PopularityTraceConfig& GetConfig () const;

  uint32_t GetUpdateIndex (double timeSeconds) const;
  uint32_t GetCenterContentId (uint32_t regionId, uint32_t updateIndex) const;
  std::vector<double> GetPopularityVector (uint32_t regionId, uint32_t updateIndex) const;
  uint32_t SampleContentId (double timeSeconds,
                            uint32_t regionId,
                            Ptr<UniformRandomVariable> randomVariable) const;

private:
  const std::vector<double>& GetCdf (uint32_t regionId, uint32_t updateIndex) const;

  PopularityTraceConfig m_config;
  mutable std::map<std::pair<uint32_t, uint32_t>, std::vector<double>> m_cdfCache;
};

} // namespace ns3

#endif // POPULARITY_TRACE_H
