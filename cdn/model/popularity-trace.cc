#include "popularity-trace.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ns3 {

PopularityTraceModel::PopularityTraceModel ()
  : m_config ()
{
}

PopularityTraceModel::PopularityTraceModel (const PopularityTraceConfig& config)
  : m_config (config)
{
  if (m_config.catalogSize == 0)
    {
      m_config.catalogSize = 1;
    }
  if (m_config.baseCenter == 0)
    {
      m_config.baseCenter = 1;
    }
}

void
PopularityTraceModel::SetConfig (const PopularityTraceConfig& config)
{
  m_config = config;
  if (m_config.catalogSize == 0)
    {
      m_config.catalogSize = 1;
    }
  if (m_config.baseCenter == 0)
    {
      m_config.baseCenter = 1;
    }
  m_cdfCache.clear ();
}

const PopularityTraceConfig&
PopularityTraceModel::GetConfig () const
{
  return m_config;
}

uint32_t
PopularityTraceModel::GetUpdateIndex (double timeSeconds) const
{
  if (m_config.updateIntervalSeconds <= 0.0 || timeSeconds <= 0.0)
    {
      return 0;
    }

  return static_cast<uint32_t> (std::floor (timeSeconds / m_config.updateIntervalSeconds));
}

uint32_t
PopularityTraceModel::GetCenterContentId (uint32_t regionId, uint32_t updateIndex) const
{
  uint32_t catalogSize = std::max<uint32_t> (1, m_config.catalogSize);
  uint32_t baseCenter = std::min (std::max<uint32_t> (1, m_config.baseCenter), catalogSize);
  uint64_t offset =
      static_cast<uint64_t> (regionId) * m_config.centerShift +
      static_cast<uint64_t> (updateIndex) * m_config.centerShift;

  return static_cast<uint32_t> ((baseCenter - 1 + offset) % catalogSize) + 1;
}

std::vector<double>
PopularityTraceModel::GetPopularityVector (uint32_t regionId, uint32_t updateIndex) const
{
  const std::vector<double>& cdf = GetCdf (regionId, updateIndex);
  std::vector<double> popularity;
  popularity.reserve (cdf.size ());

  double previous = 0.0;
  for (double cumulative : cdf)
    {
      popularity.push_back (cumulative - previous);
      previous = cumulative;
    }

  return popularity;
}

uint32_t
PopularityTraceModel::SampleContentId (double timeSeconds,
                                       uint32_t regionId,
                                       Ptr<UniformRandomVariable> randomVariable) const
{
  uint32_t updateIndex = GetUpdateIndex (timeSeconds);
  const std::vector<double>& cdf = GetCdf (regionId, updateIndex);
  double u = randomVariable ? randomVariable->GetValue (0.0, 1.0) : 0.0;
  auto it = std::lower_bound (cdf.begin (), cdf.end (), u);
  if (it == cdf.end ())
    {
      return static_cast<uint32_t> (cdf.size ());
    }
  return static_cast<uint32_t> (std::distance (cdf.begin (), it)) + 1;
}

const std::vector<double>&
PopularityTraceModel::GetCdf (uint32_t regionId, uint32_t updateIndex) const
{
  std::pair<uint32_t, uint32_t> key (regionId, updateIndex);
  auto cached = m_cdfCache.find (key);
  if (cached != m_cdfCache.end ())
    {
      return cached->second;
    }

  uint32_t catalogSize = std::max<uint32_t> (1, m_config.catalogSize);
  uint32_t center = GetCenterContentId (regionId, updateIndex);
  std::vector<double> cdf (catalogSize, 0.0);
  double sum = 0.0;

  for (uint32_t contentId = 1; contentId <= catalogSize; ++contentId)
    {
      uint32_t directDistance = contentId > center ? contentId - center : center - contentId;
      uint32_t circularDistance = std::min (directDistance, catalogSize - directDistance);
      double weight = 1.0 / std::pow (static_cast<double> (circularDistance + 1),
                                      m_config.zipfAlpha);
      sum += weight;
      cdf[contentId - 1] = sum;
    }

  if (sum <= std::numeric_limits<double>::epsilon ())
    {
      double step = 1.0 / static_cast<double> (catalogSize);
      for (uint32_t i = 0; i < catalogSize; ++i)
        {
          cdf[i] = step * (i + 1);
        }
    }
  else
    {
      for (double& cumulative : cdf)
        {
          cumulative /= sum;
        }
    }

  cdf.back () = 1.0;
  auto inserted = m_cdfCache.emplace (key, std::move (cdf));
  return inserted.first->second;
}

} // namespace ns3
