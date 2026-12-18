#ifndef CLIENT_APPLICATION_H
#define CLIENT_APPLICATION_H

#include "ns3/application.h"
#include "ns3/address.h"
#include "ns3/event-id.h"
#include "ns3/socket.h"
#include "ns3/random-variable-stream.h"
#include "ns3/nstime.h"
#include "cache-resolution-observation.h"
#include <vector>
#include <string>
#include <map>
#include <set>
#include <functional>

namespace ns3 {

class ClientApplication : public Application
{
    public:
    static TypeId GetTypeId ();
    ClientApplication ();
    virtual ~ClientApplication ();

    // DNS server address
    void SetDnsServer (InetSocketAddress dnsAddr);
    void SetOriginFallback (InetSocketAddress originAddr);
    // Register all interfaces of an origin node, independently of the preferred
    // fallback interface. Endpoint roles must not depend on display labels.
    void RegisterOriginEndpoint (InetSocketAddress originAddr);
    void SetCacheResolutionObservation (uint32_t contentId,
                                       const CacheResolutionObservation& observation);
    const CacheMissNotificationStats& GetCacheMissNotificationStats () const;
    void SetCacheFillTarget (InetSocketAddress cacheAddr);
    void SetInPathCacheFillCallbacks (std::function<void(uint32_t, uint32_t)> beginCallback,
                                      std::function<void(uint32_t, uint32_t)> completeCallback);
    // Invoked immediately before each DNS query.  A non-zero content ID keeps
    // the application in continuous, completion-driven request mode.
    void SetDynamicContentRequestCallback (std::function<uint32_t()> callback);
    void SetRequestStartCallback (std::function<void(uint32_t)> callback);

    // Mode 1: explicit request list
    void SetRequestList (const std::vector<uint32_t> &contents);

    // Mode 2: Zipf parameters
    void SetZipfParameters (uint32_t m, uint32_t M, double alpha);
    void SetResultOutput (const std::string &filePath,
                          uint32_t requestId,
                          double scheduledTime,
                          uint32_t userId = 0);
    void SetServiceNodeLabel (InetSocketAddress serviceAddr, const std::string &label);

    Time GetAverageDelay () const;
    uint64_t GetDnsQueryTxPackets () const;
    uint64_t GetDnsQueryTxBytes () const;
    uint64_t GetDnsReplyRxPackets () const;
    uint64_t GetDnsReplyRxBytes () const;
    std::string GetRequestStatus () const;
    uint32_t GetCurrentContentId () const;
    // Read-only identifier shared by the all-resolution journal and completed results.
    uint32_t GetCurrentRequestId () const { return m_resultRequestId + m_requestIndex; }
    uint32_t GetExpectedContentSize () const;
    uint32_t GetReceivedContentSize () const;
    const std::map<uint32_t, uint64_t>& GetCacheCandidateCounts () const;

    private:
    virtual void StartApplication ();
    virtual void StopApplication ();

    void SendNextRequest ();
    void HandleDnsConnect (Ptr<Socket> socket);
    void HandleDnsConnectFailed (Ptr<Socket> socket);
    void HandleDnsResponse (Ptr<Socket> socket);
    void StartContentRequests (const std::vector<InetSocketAddress>& serviceAddrs);
    void StartOriginFallbackRequest ();
    void HandleContentConnect (Ptr<Socket> socket);
    void HandleContentConnectFailed (Ptr<Socket> socket);
    void HandleContentResponse (Ptr<Socket> socket);
    void CloseLosingContentSockets (Ptr<Socket> winner);
    void HandleCacheCandidateTimeout ();
    void MarkCacheCandidateFailed (Ptr<Socket> socket, const std::string& reason);
    void CompleteContentRequest (Ptr<Socket> socket);

    uint32_t GenerateZipfRequest ();

    private:
    Address m_local;
    Address m_dnsAddr;
    InetSocketAddress m_originFallbackAddr;
    bool m_hasOriginFallbackAddr;
    std::set<InetSocketAddress> m_originEndpoints;
    CacheResolutionObservation m_cacheObservation;
    CacheMissNotificationStats m_notificationStats;
    uint32_t m_requestOriginAttempts = 0;
    uint32_t m_requestOriginAliasReplies = 0;
    uint32_t m_requestCacheMissResponses = 0;
    bool m_requestCacheCandidateTimeout = false;
    InetSocketAddress m_cacheFillTargetAddr;
    bool m_hasCacheFillTargetAddr;
    std::function<void(uint32_t, uint32_t)> m_inPathCacheFillBeginCallback;
    std::function<void(uint32_t, uint32_t)> m_inPathCacheFillCompleteCallback;
    std::function<uint32_t()> m_dynamicContentRequestCallback;
    std::function<void(uint32_t)> m_requestStartCallback;
    bool m_inPathCacheFillStarted;

    Ptr<Socket> m_dnsSocket;
    Ptr<Socket> m_contentSocket;
    std::vector<uint8_t> m_dnsResponseBuffer;
    std::vector<Ptr<Socket>> m_contentSockets;
    std::map<uint32_t, uint64_t> m_cacheCandidateCounts;
    std::map<Ptr<Socket>, InetSocketAddress> m_contentSocketAddresses;
    std::map<Ptr<Socket>, Time> m_contentRequestSendTimes;
    struct ContentResponseState
    {
        Time connectStart = Seconds(0);
        bool headerReceived = false;
        uint8_t header[12] = {};
        uint32_t headerBytes = 0;
        uint32_t responseContentId = 0;
        uint32_t expectedSize = 0;
        bool cacheHit = false;
        uint32_t receivedSize = 0;
        bool rttMeasured = false;
        Time requestSendTime = Seconds (0);
        Time rtt = Seconds (0);
        bool cacheCandidate = true;
    };
    std::map<Ptr<Socket>, ContentResponseState> m_contentResponseStates;
    EventId m_cacheCandidateTimeoutEvent;
    bool m_waitingForCacheHitCandidates;
    bool m_originFallbackActive;

    std::vector<uint32_t> m_requestList;
    uint32_t m_requestIndex;

    // Zipf mode parameters
    uint32_t m_m; // number of requests
    uint32_t m_M; // catalog size
    double   m_alpha;

    Ptr<ZipfRandomVariable> m_zipf;

    bool m_useExplicitList;
    bool m_writeResultOutput;
    std::string m_resultFilePath;
    uint32_t m_resultRequestId;
    uint32_t m_resultUserId;
    double m_scheduledRequestTime;
    std::map<InetSocketAddress, std::string> m_serviceNodeLabels;
    std::string m_currentServiceNodeLabel;
    uint32_t m_currentContentId;
    std::string m_requestStatus;
    bool m_contentHeaderReceived;
    uint8_t m_contentHeader[12];
    uint32_t m_contentHeaderBytes;
    uint32_t m_responseContentId;
    uint32_t m_expectedContentSize;
    bool m_responseCacheHit;
    uint32_t m_receivedContentSize;
    bool m_contentRttMeasured;
    Time m_contentRequestSendTime;
    Time m_contentRtt;
    uint64_t m_dnsQueryTxPackets;
    uint64_t m_dnsQueryTxBytes;
    uint64_t m_dnsReplyRxPackets;
    uint64_t m_dnsReplyRxBytes;

    std::map<uint32_t, Time> m_requestSendTime; // contentId -> send time
    Time m_dnsResolvedTime;
    Time m_totalDelay;
    uint32_t m_completedRequests;
};

} // namespace ns3

#endif /* CLIENT_APPLICATION_H */
