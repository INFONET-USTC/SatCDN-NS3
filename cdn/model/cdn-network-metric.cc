#include "cdn-network-metric.h"

#include "ns3/ipv4.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <set>

namespace ns3 {

namespace {

struct PathLabel
{
  uint32_t node;
  double propagationDelaySeconds;
  double bottleneckBandwidthBps;
  double completionTimeSeconds;
};

std::vector<double>
ComputeWeightedDijkstraCompletionTimesImpl (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t sourceSatellite,
    uint32_t contentSizeBytes,
    const std::vector<uint32_t>& targetSatellites,
    const std::vector<double>& nodeQueueDelaysSeconds)
{
  const double infinity = std::numeric_limits<double>::max ();
  std::vector<double> distances (graph.size (), infinity);
  std::set<uint32_t> remainingTargets;
  for (uint32_t target : targetSatellites)
    {
      if (target < distances.size ())
        {
          remainingTargets.insert (target);
        }
    }
  using QueueEntry = std::pair<double, uint32_t>;
  auto compare = [] (const QueueEntry& lhs, const QueueEntry& rhs) {
    return lhs.first > rhs.first;
  };
  std::priority_queue<QueueEntry, std::vector<QueueEntry>, decltype (compare)> queue (compare);

  distances[sourceSatellite] = 0.0;
  queue.push ({0.0, sourceSatellite});

  while (!queue.empty ())
    {
      auto [distance, node] = queue.top ();
      queue.pop ();

      if (distance > distances[node])
        {
          continue;
        }

      remainingTargets.erase (node);
      if (!targetSatellites.empty () && remainingTargets.empty ())
        {
          break;
        }

      for (const auto& edge : graph[node])
        {
          double safeBandwidthBps = std::max (1.0, edge.bandwidthBps);
          double nodeQueueDelaySeconds =
              node < nodeQueueDelaysSeconds.size () ? nodeQueueDelaysSeconds[node] : 0.0;
          double edgeWeight =
              edge.delaySeconds + nodeQueueDelaySeconds +
              static_cast<double> (contentSizeBytes) * 8.0 / safeBandwidthBps;
          double nextDistance = distance + edgeWeight;
          if (nextDistance < distances[edge.to])
            {
              distances[edge.to] = nextDistance;
              queue.push ({nextDistance, edge.to});
            }
        }
    }

  return distances;
}

} // namespace

std::vector<double>
ComputeShortestCompletionTimes (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t targetSatellite,
    uint32_t contentSizeBytes)
{
  const double infinity = std::numeric_limits<double>::max ();
  std::vector<std::vector<PathLabel>> labels (graph.size ());
  std::vector<double> bestCompletionTimes (graph.size (), infinity);
  auto compare = [] (const PathLabel& lhs, const PathLabel& rhs) {
    return lhs.completionTimeSeconds > rhs.completionTimeSeconds;
  };
  std::priority_queue<PathLabel, std::vector<PathLabel>, decltype (compare)> queue (compare);

  labels[targetSatellite].push_back ({targetSatellite, 0.0, infinity, 0.0});
  bestCompletionTimes[targetSatellite] = 0.0;
  queue.push (labels[targetSatellite].front ());

  while (!queue.empty ())
    {
      PathLabel current = queue.top ();
      queue.pop ();

      for (const auto& edge : graph[current.node])
        {
          double nextPropagationDelay = current.propagationDelaySeconds + edge.delaySeconds;
          double nextBottleneckBandwidth =
              std::min (current.bottleneckBandwidthBps, edge.bandwidthBps);
          double transmissionDelay =
              static_cast<double> (contentSizeBytes) * 8.0 / nextBottleneckBandwidth;
          double nextCompletionTime = nextPropagationDelay + transmissionDelay;

          bool dominated = false;
          for (const auto& label : labels[edge.to])
            {
              if (label.propagationDelaySeconds <= nextPropagationDelay &&
                  label.bottleneckBandwidthBps >= nextBottleneckBandwidth)
                {
                  dominated = true;
                  break;
                }
            }
          if (dominated)
            {
              continue;
            }

          auto& nextLabels = labels[edge.to];
          for (auto it = nextLabels.begin (); it != nextLabels.end ();)
            {
              if (nextPropagationDelay <= it->propagationDelaySeconds &&
                  nextBottleneckBandwidth >= it->bottleneckBandwidthBps)
                {
                  it = nextLabels.erase (it);
                }
              else
                {
                  ++it;
                }
            }

          PathLabel nextLabel{
              edge.to, nextPropagationDelay, nextBottleneckBandwidth, nextCompletionTime};
          nextLabels.push_back (nextLabel);
          bestCompletionTimes[edge.to] =
              std::min (bestCompletionTimes[edge.to], nextCompletionTime);
          queue.push (nextLabel);
        }
    }

  return bestCompletionTimes;
}

std::vector<double>
ComputeWeightedDijkstraCompletionTimes (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t sourceSatellite,
    uint32_t contentSizeBytes)
{
  return ComputeWeightedDijkstraCompletionTimesImpl (
      graph, sourceSatellite, contentSizeBytes, {}, {});
}

std::vector<double>
ComputeWeightedDijkstraCompletionTimesToTargets (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t sourceSatellite,
    uint32_t contentSizeBytes,
    const std::vector<uint32_t>& targetSatellites,
    const std::vector<double>& nodeQueueDelaysSeconds)
{
  return ComputeWeightedDijkstraCompletionTimesImpl (
      graph, sourceSatellite, contentSizeBytes, targetSatellites, nodeQueueDelaysSeconds);
}

Ipv4Address
GetFirstNonLoopbackAddress (Ptr<Node> node)
{
  Ptr<Ipv4> ipv4 = node->GetObject<Ipv4> ();
  for (uint32_t i = 0; i < ipv4->GetNInterfaces (); ++i)
    {
      for (uint32_t j = 0; j < ipv4->GetNAddresses (i); ++j)
        {
          Ipv4Address address = ipv4->GetAddress (i, j).GetLocal ();
          if (!address.IsLocalhost () && !address.IsAny ())
            {
              return address;
            }
        }
    }
  return Ipv4Address::GetZero ();
}

} // namespace ns3
