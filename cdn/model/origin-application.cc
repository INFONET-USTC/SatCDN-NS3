#include "origin-application.h"
#include "ns3/log.h"
#include "ns3/inet-socket-address.h"
#include "ns3/packet.h"
#include "ns3/tcp-socket-factory.h"
#include "ns3/core-module.h"
#include <algorithm>
#include <cstring>

namespace ns3 {

NS_LOG_COMPONENT_DEFINE ("OriginApplication");
NS_OBJECT_ENSURE_REGISTERED (OriginApplication);

namespace {

constexpr uint32_t kContentHeaderSize = 12;
constexpr uint32_t kContentChunkSize = 1024;

Ptr<Packet>
CreateContentChunk (uint32_t contentId, uint32_t totalSize, uint32_t offset, uint32_t maxBytes)
{
  uint8_t header[kContentHeaderSize];
  uint32_t cacheHitFlag = 0;
  std::memcpy (header, &contentId, sizeof (contentId));
  std::memcpy (header + 4, &totalSize, sizeof (totalSize));
  std::memcpy (header + 8, &cacheHitFlag, sizeof (cacheHitFlag));

  uint32_t chunkSize = std::min (maxBytes, totalSize - offset);

  if (offset < kContentHeaderSize)
    {
      uint32_t headerBytes = std::min (chunkSize, kContentHeaderSize - offset);
      Ptr<Packet> packet = Create<Packet> (header + offset, headerBytes);
      if (chunkSize > headerBytes)
        {
          packet->AddAtEnd (Create<Packet> (chunkSize - headerBytes));
        }
      return packet;
    }

  return Create<Packet> (chunkSize);
}

} // namespace

TypeId
OriginApplication::GetTypeId (void)
{
  static TypeId tid = TypeId ("ns3::OriginApplication")
    .SetParent<Application> ()
    .SetGroupName ("Applications")
    .AddConstructor<OriginApplication> ()
    .AddAttribute ("Local",
                   "Local address to bind",
                   AddressValue (),
                   MakeAddressAccessor (&OriginApplication::m_local),
                   MakeAddressChecker ())
    .AddAttribute ("TotalBytesSent",
                   "Total bytes sent by origin",
                   UintegerValue (0),
                   MakeUintegerAccessor (&OriginApplication::m_totalBytesSent),
                   MakeUintegerChecker<uint64_t> ());
  return tid;
}

OriginApplication::OriginApplication ()
  : m_socket (0),
    m_totalBytesSent (0)
{
  NS_LOG_FUNCTION (this);
}

OriginApplication::~OriginApplication ()
{
  NS_LOG_FUNCTION (this);
  m_socket = 0;
}

void
OriginApplication::AddContent (uint32_t contentId, uint32_t size)
{
  m_contentTable[contentId] = size;
}

void
OriginApplication::StartApplication (void)
{
  NS_LOG_FUNCTION (this);

  if (!m_socket)
    {
      m_socket = Socket::CreateSocket (GetNode (), TcpSocketFactory::GetTypeId ());
      m_socket->Bind (m_local);
      m_socket->Listen ();
      m_socket->SetAcceptCallback (
          MakeCallback (&OriginApplication::ConnectionRequested, this),
          MakeCallback (&OriginApplication::HandleAccept, this));
    }
}

void
OriginApplication::StopApplication (void)
{
  NS_LOG_FUNCTION (this);

  if (m_socket)
    {
      m_socket->Close ();
      m_socket->SetRecvCallback (MakeNullCallback<void, Ptr<Socket> > ());
    }

  for (auto &socket : m_connections)
    {
      socket->Close ();
    }
  m_connections.clear ();
  m_sendStates.clear ();
}

bool
OriginApplication::ConnectionRequested (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_FUNCTION (this << socket << from);
  return true;
}

void
OriginApplication::HandleAccept (Ptr<Socket> socket, const Address &from)
{
  NS_LOG_INFO ("Origin accepted connection from " << InetSocketAddress::ConvertFrom (from).GetIpv4 ());
  socket->SetRecvCallback (MakeCallback (&OriginApplication::HandleRead, this));
  m_connections.push_back (socket);
}

void
OriginApplication::HandleRead (Ptr<Socket> socket)
{
  Ptr<Packet> packet;
  Address from;

  while ((packet = socket->RecvFrom (from)))
    {
      if (packet->GetSize () == 0)
        {
          break;
        }

      uint32_t contentId;
      packet->CopyData (reinterpret_cast<uint8_t*> (&contentId), sizeof(uint32_t));

      NS_LOG_INFO ("Origin received request for content " << contentId);
      SendContent (socket, contentId);
    }
}

void
OriginApplication::SendContent (Ptr<Socket> socket, uint32_t contentId)
{
  auto it = m_contentTable.find (contentId);
  if (it == m_contentTable.end ())
    {
      NS_LOG_WARN ("Requested content not found: " << contentId);
      return;
    }

  uint32_t size = it->second;

  uint32_t payloadSize = std::max<uint32_t> (size, kContentHeaderSize);

  m_totalBytesSent += payloadSize;
  m_sendStates[socket] = SendState{contentId, payloadSize, 0};
  socket->SetSendCallback (MakeCallback (&OriginApplication::HandleContentSendAvailable, this));
  ContinueContentSend (socket);

  NS_LOG_INFO ("Origin starts sending content " << contentId
                << " size=" << payloadSize
                << " totalBytesSent=" << m_totalBytesSent);
}

void
OriginApplication::ContinueContentSend (Ptr<Socket> socket)
{
  auto stateIt = m_sendStates.find (socket);
  if (stateIt == m_sendStates.end ())
    {
      return;
    }

  SendState &state = stateIt->second;
  while (state.sentBytes < state.totalSize)
    {
      uint32_t remaining = state.totalSize - state.sentBytes;
      uint32_t chunkSize = std::min (kContentChunkSize, remaining);
      Ptr<Packet> chunk = CreateContentChunk (state.contentId, state.totalSize, state.sentBytes, chunkSize);
      int sent = socket->Send (chunk);
      if (sent <= 0)
        {
          return;
        }
      state.sentBytes += static_cast<uint32_t> (sent);
    }

  NS_LOG_INFO ("Origin sent content " << state.contentId
               << " size=" << state.totalSize);
  socket->SetSendCallback (MakeNullCallback<void, Ptr<Socket>, uint32_t> ());
  m_sendStates.erase (stateIt);
}

void
OriginApplication::HandleContentSendAvailable (Ptr<Socket> socket, uint32_t available)
{
  ContinueContentSend (socket);
}

} // namespace ns3
