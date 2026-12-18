#ifndef ORIGIN_APPLICATION_H
#define ORIGIN_APPLICATION_H


#include "ns3/application.h"
#include "ns3/address.h"
#include "ns3/ptr.h"
#include "ns3/socket.h"
#include "ns3/event-id.h"
#include <map>
#include <vector>


namespace ns3 
{

    class OriginApplication : public Application
    {
        public:
        static TypeId GetTypeId (void);
        OriginApplication ();
        virtual ~OriginApplication ();


        void AddContent (uint32_t contentId, uint32_t size);


        protected:
        virtual void StartApplication (void);
        virtual void StopApplication (void);


        private:
        bool ConnectionRequested (Ptr<Socket> socket, const Address &from);
        void HandleAccept (Ptr<Socket> socket, const Address &from);
        void HandleRead (Ptr<Socket> socket);
        void SendContent (Ptr<Socket> socket, uint32_t contentId);
        void ContinueContentSend (Ptr<Socket> socket);
        void HandleContentSendAvailable (Ptr<Socket> socket, uint32_t available);


        Ptr<Socket> m_socket;
        std::vector<Ptr<Socket>> m_connections;
        Address m_local;


        // contentId -> size (bytes)
        std::map<uint32_t, uint32_t> m_contentTable;

        struct SendState
        {
            uint32_t contentId;
            uint32_t totalSize;
            uint32_t sentBytes;
        };
        std::map<Ptr<Socket>, SendState> m_sendStates;


        uint64_t m_totalBytesSent;
    };


} // namespace ns3

#endif // ORIGIN_APPLICATION_H
