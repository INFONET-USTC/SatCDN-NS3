#ifndef CDN_SATELLITE_SERVICE_OBSERVER_H
#define CDN_SATELLITE_SERVICE_OBSERVER_H

#include "ns3/client-application.h"
#include "ns3/channel.h"
#include "ns3/ipv4-header.h"
#include "ns3/ipv4.h"
#include "ns3/node-container.h"
#include "ns3/simulator.h"
#include "ns3/tcp-header.h"

#include <functional>
#include <iomanip>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace ns3
{

// Passive, optional accounting. Records TCP response flows and the physical
// links they use; completed objects are joined by requestId in the summarizer.
// No packet tags, extra events, random draws, cache reads or routing changes.
class CdnSatelliteServiceObserver
{
public:
    void Attach(const NodeContainer& satellites,
                const NodeContainer& users,
                Ptr<Node> ground,
                const std::vector<Ptr<ClientApplication>>& clients,
                std::function<uint32_t(uint32_t)> contentSize)
    {
        m_clients = clients;
        m_contentSize = std::move(contentSize);
        for (uint32_t i = 0; i < satellites.GetN(); ++i)
            m_labels[satellites.Get(i)->GetId()] = "satellite-" + std::to_string(i);
        for (uint32_t i = 0; i < users.GetN(); ++i)
        {
            m_labels[users.Get(i)->GetId()] = "user-" + std::to_string(i);
            m_users[users.Get(i)->GetId()] = i;
        }
        m_labels[ground->GetId()] = "ground";
        NodeContainer nodes(satellites);
        nodes.Add(users);
        nodes.Add(ground);
        for (auto it = nodes.Begin(); it != nodes.End(); ++it)
        {
            auto node = *it;
            auto ipv4 = node->GetObject<Ipv4>();
            for (uint32_t i = 1; i < ipv4->GetNInterfaces(); ++i)
            {
                for (uint32_t j = 0; j < ipv4->GetNAddresses(i); ++j)
                    m_owners[ipv4->GetAddress(i, j).GetLocal().Get()] = node->GetId();
                auto device = ipv4->GetNetDevice(i);
                auto channel = device->GetChannel();
                NS_ABORT_MSG_IF(!channel || channel->GetNDevices() != 2,
                                "Service observer requires point-to-point links");
                auto other = channel->GetDevice(0) == device ? channel->GetDevice(1)
                                                             : channel->GetDevice(0);
                m_peers[{node->GetId(), i}] = other->GetNode()->GetId();
            }
            ipv4->TraceConnectWithoutContext("Tx", MakeCallback(&CdnSatelliteServiceObserver::Tx, this));
            ipv4->TraceConnectWithoutContext("Rx", MakeCallback(&CdnSatelliteServiceObserver::Rx, this));
        }
    }

    void Write(std::ostream& flows, std::ostream& links, std::ostream& topology) const
    {
        flows << "flowId,requestId,userId,contentId,contentSizeBytes,serviceNode,serviceIpv4,"
                 "servicePort,clientIpv4,clientPort,firstObservedSeconds\n";
        links << "flowId,fromNode,toNode,txPackets,txIpBytes,txTcpPayloadBytes,"
                 "rxPackets,rxIpBytes,rxTcpPayloadBytes\n";
        for (const auto& [key, flow] : m_flows)
        {
            const auto& [server, serverPort, client, clientPort] = key;
            flows << flow.id << ',' << flow.request << ',' << flow.user << ',' << flow.content
                  << ',' << flow.size << ',' << m_labels.at(m_owners.at(server)) << ','
                  << Ipv4Address(server) << ',' << serverPort << ',' << Ipv4Address(client)
                  << ',' << clientPort << ',' << std::setprecision(12) << flow.firstTime << '\n';
            for (const auto& [edge, count] : flow.links)
            {
                links << flow.id << ',' << m_labels.at(edge.first) << ','
                      << m_labels.at(edge.second) << ',' << count.txPackets << ','
                      << count.txBytes << ',' << count.txPayload << ',' << count.rxPackets
                      << ',' << count.rxBytes << ',' << count.rxPayload << '\n';
            }
        }
        topology << "node,ipv4Interface,peerNode\n";
        for (const auto& [endpoint, peer] : m_peers)
            topology << m_labels.at(endpoint.first) << ',' << endpoint.second << ','
                     << m_labels.at(peer) << '\n';
    }

private:
    using Key = std::tuple<uint32_t, uint16_t, uint32_t, uint16_t>;
    struct Counts
    {
        uint64_t txPackets = 0, txBytes = 0, txPayload = 0;
        uint64_t rxPackets = 0, rxBytes = 0, rxPayload = 0;
    };
    struct Flow
    {
        uint64_t id;
        uint32_t request, user, content, size;
        double firstTime;
        std::map<std::pair<uint32_t, uint32_t>, Counts> links;
    };
    std::map<uint32_t, std::string> m_labels;
    std::map<uint32_t, uint32_t> m_users, m_owners;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> m_peers;
    std::map<Key, Flow> m_flows;
    std::vector<Ptr<ClientApplication>> m_clients;
    std::function<uint32_t(uint32_t)> m_contentSize;

    void Observe(Ptr<const Packet> packet, Ptr<Ipv4> ipv4, uint32_t interface, bool transmit)
    {
        if (interface == 0) return;
        auto copy = packet->Copy();
        Ipv4Header ip;
        copy->RemoveHeader(ip);
        if (ip.GetProtocol() != 6 || ip.GetFragmentOffset() != 0) return;
        TcpHeader tcp;
        copy->RemoveHeader(tcp);
        const auto src = m_owners.find(ip.GetSource().Get());
        const auto dst = m_owners.find(ip.GetDestination().Get());
        if (src == m_owners.end() || dst == m_owners.end()) return;
        const uint32_t node = ipv4->GetObject<Node>()->GetId();
        // Register every candidate at the user's SYN, before its first response.
        // Keep that context for late packets after the user starts its next item.
        if (transmit && node == src->second && m_users.count(src->second) &&
            ((tcp.GetDestinationPort() >= 6000 && tcp.GetDestinationPort() < 7000) ||
             tcp.GetDestinationPort() == 7000) && (tcp.GetFlags() & TcpHeader::SYN))
        {
            const Key key{ip.GetDestination().Get(), tcp.GetDestinationPort(),
                          ip.GetSource().Get(), tcp.GetSourcePort()};
            if (!m_flows.count(key))
            {
                const uint32_t user = m_users.at(src->second);
                auto app = m_clients.at(user);
                const uint32_t content = app->GetCurrentContentId();
                m_flows.emplace(key, Flow{m_flows.size() + 1, app->GetCurrentRequestId(),
                                         user, content, m_contentSize(content),
                                         Simulator::Now().GetSeconds(), {}});
            }
            return;
        }
        // Only the response direction, including rejected candidates and tails.
        const Key key{ip.GetSource().Get(), tcp.GetSourcePort(),
                      ip.GetDestination().Get(), tcp.GetDestinationPort()};
        auto flow = m_flows.find(key);
        if (flow == m_flows.end()) return;
        const uint32_t peer = m_peers.at({node, interface});
        const auto edge = transmit ? std::make_pair(node, peer) : std::make_pair(peer, node);
        auto& count = flow->second.links[edge];
        if (transmit)
        {
            ++count.txPackets;
            count.txBytes += packet->GetSize();
            count.txPayload += copy->GetSize();
        }
        else
        {
            ++count.rxPackets;
            count.rxBytes += packet->GetSize();
            count.rxPayload += copy->GetSize();
        }
    }
    void Tx(Ptr<const Packet> p, Ptr<Ipv4> ip, uint32_t i) { Observe(p, ip, i, true); }
    void Rx(Ptr<const Packet> p, Ptr<Ipv4> ip, uint32_t i) { Observe(p, ip, i, false); }
};

} // namespace ns3
#endif
