#include "ns3/core-module.h"
#include "ns3/network-module.h"
#include "ns3/internet-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/applications-module.h"

#include "ns3/cdn-helper.h"

using namespace ns3;

int main(int argc, char *argv[])
{
    Time::SetResolution(Time::NS);
    LogComponentEnable("ClientApplication", LOG_LEVEL_INFO);
    LogComponentEnable("CacheApplication", LOG_LEVEL_INFO);
    LogComponentEnable("DnsServerApplication", LOG_LEVEL_INFO);

    // =============================
    // 1. 创建节点
    // =============================
    Ptr<Node> userNode = CreateObject<Node>();
    Ptr<Node> dnsNode = CreateObject<Node>();
    Ptr<Node> originNode = CreateObject<Node>();
    NodeContainer cacheNodes;
    cacheNodes.Create(3);

    NodeContainer clientNodes(userNode);
    NodeContainer dnsNodes(dnsNode);
    NodeContainer originNodes(originNode);

    // =============================
    // 2. 安装网络设备和 P2P 信道
    // =============================
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue("10Mbps"));
    p2p.SetChannelAttribute("Delay", StringValue("10ms"));

    InternetStackHelper internet;
    internet.Install(userNode);
    internet.Install(dnsNode);
    internet.Install(originNode);
    internet.Install(cacheNodes);

    Ipv4AddressHelper address;

    // --- 用户到 DNS ---
    NetDeviceContainer nd_user_dns = p2p.Install(userNode, dnsNode);
    address.SetBase("10.1.0.0", "255.255.255.0");
    Ipv4InterfaceContainer if_user_dns = address.Assign(nd_user_dns);

    // --- 用户到缓存 3 个 ---
    for (uint32_t i = 0; i < cacheNodes.GetN(); ++i)
    {
        NetDeviceContainer nd = p2p.Install(userNode, cacheNodes.Get(i));
        std::ostringstream subnet;
        subnet << "10.1." << (i + 1) << ".0";
        address.SetBase(subnet.str().c_str(), "255.255.255.0");
        address.Assign(nd);
    }

    // --- 缓存到源服务器 ---
    for (uint32_t i = 0; i < cacheNodes.GetN(); ++i)
    {
        NetDeviceContainer nd = p2p.Install(cacheNodes.Get(i), originNode);
        std::ostringstream subnet;
        subnet << "10.2." << (i + 1) << ".0";
        address.SetBase(subnet.str().c_str(), "255.255.255.0");
        address.Assign(nd);
    }

    // =============================
    // 3. 安装 CDN 应用
    // =============================
    CdnHelper cdn(dnsNodes, cacheNodes, originNodes, clientNodes);

    // DNS 端口 5000
    cdn.InstallDnsServer(5000);

    // Cache 50 MB，端口从6000开始
    cdn.InstallCacheServers(50 * 1024 * 1024, 6000);

    // 边缘缓存节点预缓存内容 1、2、3，每个内容大小 100 字节
    for (uint32_t i = 0; i < cacheNodes.GetN(); ++i)
    {
        cdn.PreloadCacheContent(i, 1, 1<<20);
        cdn.PreloadCacheContent(i, 2, 100);
        cdn.PreloadCacheContent(i, 3, 100);
    }

    // Origin 端口 7000
    cdn.InstallOriginServers(7000);

    // Client 请求文件 1
    std::vector<std::vector<uint32_t>> requests(1);
    requests[0].push_back(1);
    cdn.InstallClients(requests, 8000);

    // =============================
    // 4. 启动仿真
    // =============================
    Simulator::Stop(Seconds(5.0));
    Simulator::Run();
    Simulator::Destroy();

    return 0;
}
