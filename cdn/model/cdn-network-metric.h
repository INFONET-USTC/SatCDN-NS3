#ifndef CDN_NETWORK_METRIC_H
#define CDN_NETWORK_METRIC_H

#include "ns3/channel.h"
#include "ns3/ipv4-address.h"
#include "ns3/net-device-container.h"
#include "ns3/node.h"
#include "ns3/ptr.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ns3 {

struct LinkMetric
{
  uint32_t to;
  double delaySeconds;
  double bandwidthBps;
};

struct DynamicLink
{
  NetDeviceContainer devices;
  Ptr<Channel> channel;
  bool isSatelliteLink;
  uint32_t satelliteA;
  uint32_t satelliteB;
  std::string label;
  double propagationDelaySeconds;
  double delaySeconds;
  double baseBandwidthBps;
  double bandwidthBps;
  double fluidBackgroundLoadBps;
  double fluidBackgroundSegmentStartBps;
  double fluidBackgroundTargetBps;
  double fluidBackgroundTargetUpdateTimeSeconds;
  double collectedFluidBackgroundLoadBps;
  double collectedFluidBackgroundTargetBps;
  double collectedBandwidthBps;
  double packetLossRate;
  double queueUtilization;
  double queueDelaySeconds;
  double queuePeriodStartUtilization;
  double queueUtilizationSum;
  double queueUtilizationSquaredSum;
  uint32_t queueSampleCount;
  bool hasCollectedQueueState;
  double collectedQueueUpdateTimeSeconds;
  double collectedQueueMeanUtilization;
  double collectedQueueVarianceUtilization;
  double collectedQueueChangeRatePerSecond;
  double collectedQueueUtilization;
  // Residual standard deviation and R^2 of the least-squares queue trend.
  // They travel with the node state advertisement and are used to quantify
  // how much trust the resolver should place in a short-term prediction.
  double collectedQueuePredictionError;
  double collectedQueueTrendR2;
  double queueSampleTimeSum;
  double queueSampleTimeSquaredSum;
  double queueSampleUtilizationTimeSum;
  bool hasCollectedLinkDelayState;
  double collectedLinkDelayUpdateTimeSeconds;
  double collectedLinkDelaySeconds;
  double collectedLinkDelayChangeRateMsPerSecond;
};

std::vector<double> ComputeShortestCompletionTimes (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t targetSatellite,
    uint32_t contentSizeBytes);

std::vector<double> ComputeWeightedDijkstraCompletionTimes (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t sourceSatellite,
    uint32_t contentSizeBytes);

std::vector<double> ComputeWeightedDijkstraCompletionTimesToTargets (
    const std::vector<std::vector<LinkMetric>>& graph,
    uint32_t sourceSatellite,
    uint32_t contentSizeBytes,
    const std::vector<uint32_t>& targetSatellites,
    const std::vector<double>& nodeQueueDelaysSeconds = {});

Ipv4Address GetFirstNonLoopbackAddress (Ptr<Node> node);

} // namespace ns3

#endif // CDN_NETWORK_METRIC_H
