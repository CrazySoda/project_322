/*
 * Hystart++ Implementation in NS-3 (scratch/hystartpp_test.cc)
 * Based on RFC 9406
 */

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/stats-module.h"

using namespace ns3;
using namespace std;

NS_LOG_COMPONENT_DEFINE("HystartPlusPlusTest");

// ===========================================================================
// TcpHystartPlusPlus Class Definition
// ===========================================================================

class TcpHystartPlusPlus : public TcpLinuxReno
{
  public:
    static TypeId GetTypeId(void);
    TcpHystartPlusPlus();
    TcpHystartPlusPlus(const TcpHystartPlusPlus& sock);
    virtual ~TcpHystartPlusPlus();

    virtual string GetName() const;
    virtual Ptr<TcpCongestionOps> Fork();
    virtual void PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt);
    virtual uint32_t SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked);

  protected:
    // Helper methods
    void ResetHystartPlusPlus(Ptr<TcpSocketState> tcb);
    void CheckCycle(Ptr<TcpSocketState> tcb, const Time& rtt);

  private:
    // Hystart++ Constants (RFC 9406 values/defaults) - https://www.rfc-editor.org/rfc/rfc9406.html#section-4.3
    static const uint32_t N_RTT_SAMPLE = 8;
    static const uint32_t L = 8; // Limit for cwnd growth
    static const uint32_t CSS_GROWTH_DIVISOR = 4;
    static const uint32_t CSS_ROUNDS = 5;

    // Threshold constants (using Time for convenience)
    static const int64_t MIN_RTT_THRESH_US = 4000;  // 4ms
    static const int64_t MAX_RTT_THRESH_US = 16000; // 16ms
    static const uint32_t MIN_RTT_DIVISOR = 8;

    // State Variables
    Time m_lastRoundMinRTT;
    Time m_currentRoundMinRTT;
    Time m_currRTT;
    Time m_cssBaselineMinRtt;

    uint32_t m_rttSampleCount;
    SequenceNumber32 m_windowEnd;
    bool m_inCss; // True if in Congestion Signal Suppression phase
    uint32_t m_cssRoundCount;
    bool m_initialized; // To handle first call initialization
};

NS_OBJECT_ENSURE_REGISTERED(TcpHystartPlusPlus);

TypeId
TcpHystartPlusPlus::GetTypeId(void)
{
    static TypeId tid = TypeId("ns3::TcpHystartPlusPlus")
                            .SetParent<TcpLinuxReno>()
                            .SetGroupName("Internet")
                            .AddConstructor<TcpHystartPlusPlus>();
    return tid;
}

TcpHystartPlusPlus::TcpHystartPlusPlus()
    : TcpLinuxReno(),
      m_lastRoundMinRTT(Time::Max()),
      m_currentRoundMinRTT(Time::Max()),
      m_currRTT(Time::Max()),
      m_cssBaselineMinRtt(Time::Max()),
      m_rttSampleCount(0),
      m_windowEnd(0),
      m_inCss(false),
      m_cssRoundCount(0),
      m_initialized(false)
{
}

TcpHystartPlusPlus::TcpHystartPlusPlus(const TcpHystartPlusPlus& sock)
    : TcpLinuxReno(sock),
      m_lastRoundMinRTT(sock.m_lastRoundMinRTT),
      m_currentRoundMinRTT(sock.m_currentRoundMinRTT),
      m_currRTT(sock.m_currRTT),
      m_cssBaselineMinRtt(sock.m_cssBaselineMinRtt),
      m_rttSampleCount(sock.m_rttSampleCount),
      m_windowEnd(sock.m_windowEnd),
      m_inCss(sock.m_inCss),
      m_cssRoundCount(sock.m_cssRoundCount),
      m_initialized(sock.m_initialized)
{
}

TcpHystartPlusPlus::~TcpHystartPlusPlus()
{
}

string
TcpHystartPlusPlus::GetName() const
{
    return "TcpHystartPlusPlus";
}

Ptr<TcpCongestionOps>
TcpHystartPlusPlus::Fork()
{
    return CopyObject<TcpHystartPlusPlus>(this);
}

void
TcpHystartPlusPlus::ResetHystartPlusPlus(Ptr<TcpSocketState> tcb)
{
    NS_LOG_INFO("Resetting Hystart++ State");
    m_lastRoundMinRTT = Time::Max();
    m_currentRoundMinRTT = Time::Max();
    m_currRTT = Time::Max();
    m_cssBaselineMinRtt = Time::Max();
    m_rttSampleCount = 0;
    m_inCss = false;
    m_cssRoundCount = 0;

    // Re-initialize round tracking
    m_windowEnd = tcb->m_nextTxSequence; // Using temp next seq as proxy for SND.NXT if needed,
                                         // or rely on normal update
    // Actually, tcb->m_nextTxSequence is better but it's not always in tcb public interface
    // depending on ns-3 version. TcpSocketState has m_nextTxSequence. Use that.
    m_windowEnd = tcb->m_nextTxSequence;
    m_initialized = true;
}

void
TcpHystartPlusPlus::PktsAcked(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked, const Time& rtt)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked << rtt);

    // Initialize if needed
    if (!m_initialized)
    {
        ResetHystartPlusPlus(tcb);
    }

    if (tcb->m_cWnd >= tcb->m_ssThresh)
    {
        // In Congestion Avoidance, Hystart++ is not active (except reset on loss which happens in
        // other callbacks) But we might need to track rounds/RTTs if we were to support re-entering
        // SS (RTO). For now, adhere to RFC: "If loss ... observed ... enter CA". Reset is handled
        // if NewReno triggers loss state. But here we just update RTTs for potential future use or
        // if we are still tracking.
        return;
    }

    // --- Hystart++ RTT Sampling ---
    m_currRTT = rtt;
    if (m_currentRoundMinRTT > rtt)
    {
        m_currentRoundMinRTT = rtt;
    }
    m_rttSampleCount++;

    CheckCycle(tcb, rtt);
}

void
TcpHystartPlusPlus::CheckCycle(Ptr<TcpSocketState> tcb, const Time& rtt)
{
    // Check if round has ended
    if (tcb->m_lastAckedSeq >= m_windowEnd)
    {
        NS_LOG_INFO("Round ended. SampleCount="
                    << m_rttSampleCount
                    << " CurrRoundMin=" << m_currentRoundMinRTT.GetMilliSeconds() << "ms"
                    << " LastRoundMin=" << m_lastRoundMinRTT.GetMilliSeconds() << "ms");

        // Start of new round
        // 1. Logic to enter CSS or Exit CSS

        if (!m_inCss)
        {
            // In Standard Slow Start
            // Check trigger
            if (m_rttSampleCount >= N_RTT_SAMPLE && m_currentRoundMinRTT != Time::Max() &&
                m_lastRoundMinRTT != Time::Max())
            {
                // RttThresh = max(MIN_RTT_THRESH, min(lastRoundMinRTT / MIN_RTT_DIVISOR,
                // MAX_RTT_THRESH))
                int64_t lastRttUs = m_lastRoundMinRTT.GetMicroSeconds();
                int64_t threshUs =
                    max(MIN_RTT_THRESH_US,
                             min(lastRttUs / (int64_t)MIN_RTT_DIVISOR, MAX_RTT_THRESH_US));
                Time rttThresh = MicroSeconds(threshUs);

                if (m_currentRoundMinRTT >= m_lastRoundMinRTT + rttThresh)
                {
                    NS_LOG_INFO("Hystart++ Triggered! Entering CSS. Delay increased by "
                                << (m_currentRoundMinRTT - m_lastRoundMinRTT).GetMicroSeconds()
                                << "us"
                                << " (Thresh=" << threshUs << "us)");
                    m_inCss = true;
                    m_cssBaselineMinRtt = m_currentRoundMinRTT;
                    m_cssRoundCount = 0;
                }
            }
        }
        else
        {
            // In CSS
            // Check for spurious exit
            if (m_rttSampleCount >= N_RTT_SAMPLE)
            {
                if (m_currentRoundMinRTT < m_cssBaselineMinRtt)
                {
                    NS_LOG_INFO("Spurious CSS detected. Resuming Standard Slow Start.");
                    m_inCss = false;
                    m_cssBaselineMinRtt = Time::Max();
                    m_cssRoundCount = 0;
                }
            }

            m_cssRoundCount++;
            if (m_cssRoundCount >= CSS_ROUNDS)
            {
                // Enter Congestion Avoidance
                NS_LOG_INFO("CSS Rounds Complete (" << CSS_ROUNDS
                                                    << "). Entering Congestion Avoidance.");
                tcb->m_ssThresh = tcb->m_cWnd;
                m_inCss = false; // Effectively effectively we are now in CA, so CSS logic stops
                                 // because Cwnd >= SSThresh
            }
        }

        // 2. Update Round Variables
        m_lastRoundMinRTT = m_currentRoundMinRTT;
        m_currentRoundMinRTT = Time::Max();
        m_rttSampleCount = 0;
        m_windowEnd = tcb->m_nextTxSequence;
    }
}

uint32_t
TcpHystartPlusPlus::SlowStart(Ptr<TcpSocketState> tcb, uint32_t segmentsAcked)
{
    NS_LOG_FUNCTION(this << tcb << segmentsAcked);

    if (segmentsAcked == 0)
    {
        return segmentsAcked;
    }

    // Ensure initialization
    if (!m_initialized)
        ResetHystartPlusPlus(tcb);

    //extra checks    
    // If in CA, let base class handle it (though normally SlowStart isn't called in CA)
    if (tcb->m_cWnd >= tcb->m_ssThresh)
    {
        return TcpLinuxReno::SlowStart(tcb,
                                       segmentsAcked); // Should not happen often if properly gated
    }

    // Calculate N bytes acknowledged
    uint32_t N = segmentsAcked * tcb->m_segmentSize;

    if (!m_inCss)
    {
        // Standard Slow Start with Limit L
        // cwnd = cwnd + min(N, L * SMSS)
        // Note: ns-3 TcpLinuxReno::SlowStart usually returns the ACK count to add to cwnd (in
        // segments or bytes depends on implementation, but standard correct way in ns-3 override is
        // to update cwnd yourself or return segments to add) Wait, look at TcpLinuxReno::SlowStart
        // signature. It returns uint32_t. In ns-3 TcpCongestionOps, SlowStart returns "the number
        // of segments properly acked ... minus the difference..." Actually, looking at source,
        // TcpLinuxReno::SlowStart implementations often just return segmentsAcked if standard Reno
        // behavior is desired, OR they modify tcb->m_cWnd directly. Let's modify m_cWnd directly
        // and return 0 (or segmentsAcked-used). However, TcpCongestionOps::IncreaseWindow calls
        // SlowStart. Let's look at TcpLinuxReno::IncreaseWindow (which we inherited):
        /*
           if (tcb->m_cWnd < tcb->m_ssThresh) {
               uint32_t handled = SlowStart(tcb, segmentsAcked);
               segmentsAcked -= handled;
           }
        */
        // So SlowStart should return how many segments it 'consumed' for increasing the window.

        uint32_t limitBytes = L * tcb->m_segmentSize;
        uint32_t addedBytes = min(N, limitBytes);

        tcb->m_cWnd += addedBytes;

        NS_LOG_INFO("SS Update: Cwnd=" << tcb->m_cWnd << " (+ " << addedBytes << ")");

        return segmentsAcked; // We handled all acks effectively in terms of processing
    }
    else
    {
        // CSS Phase
        // cwnd = cwnd + (min(N, L * SMSS) / CSS_GROWTH_DIVISOR)
        uint32_t limitBytes = L * tcb->m_segmentSize;
        uint32_t numerator = min(N, limitBytes);
        uint32_t addedBytes = numerator / CSS_GROWTH_DIVISOR;

        tcb->m_cWnd += addedBytes;

        NS_LOG_INFO("CSS Update: Cwnd=" << tcb->m_cWnd << " (+ " << addedBytes << ")");

        return segmentsAcked;
    }
}

// ===========================================================================
// Simulation Script
// ===========================================================================

void
TraceCwnd(uint32_t oldCwnd, uint32_t newCwnd)
{
    cout << Simulator::Now().GetSeconds() << " " << newCwnd << endl;
}

void
ConnectCwndTrace()
{
    Config::ConnectWithoutContext("/NodeList/0/$ns3::TcpL4Protocol/SocketList/0/CongestionWindow",
                                  MakeCallback(&TraceCwnd));
}

int
main(int argc, char* argv[])
{
    CommandLine cmd(__FILE__);
    cmd.Parse(argc, argv);

    // Enable logging
    LogComponentEnable("HystartPlusPlusTest", LOG_LEVEL_INFO);

    // Configuration - Enable HyStart++ as the congestion control algorithm
    Config::SetDefault("ns3::TcpL4Protocol::SocketType", TypeIdValue(TcpHystartPlusPlus::GetTypeId()));
    // Set larger initial cwnd? RFC 6928 says 10.
    Config::SetDefault("ns3::TcpSocket::InitialCwnd", UintegerValue(10));
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1448));
    Config::SetDefault("ns3::TcpSocket::DelAckCount",
                       UintegerValue(1)); // Disable delayed acks to see clear per-ack behavior

    // Dumbbell Topology
    // N0 --(100Mbps, 1ms)-- R0 --(10Mbps, 20ms)-- R1 --(100Mbps, 1ms)-- N1

    NodeContainer senders, routers, receivers;
    senders.Create(1);
    routers.Create(2);
    receivers.Create(1);

    PointToPointHelper p2pLeaf;
    p2pLeaf.SetDeviceAttribute("DataRate", StringValue("100Mbps"));
    p2pLeaf.SetChannelAttribute("Delay", StringValue("1ms"));

    PointToPointHelper p2pBottle;
    p2pBottle.SetDeviceAttribute("DataRate", StringValue("10Mbps"));
    p2pBottle.SetChannelAttribute("Delay", StringValue("20ms"));
    p2pBottle.SetQueue("ns3::DropTailQueue",
                       "MaxSize",
                       StringValue("100p")); // Small queue to force congestion

    NetDeviceContainer d0 = p2pLeaf.Install(senders.Get(0), routers.Get(0));
    NetDeviceContainer d1 = p2pBottle.Install(routers.Get(0), routers.Get(1));
    NetDeviceContainer d2 = p2pLeaf.Install(routers.Get(1), receivers.Get(0));

    InternetStackHelper stack;
    stack.Install(senders);
    stack.Install(routers);
    stack.Install(receivers);

    Ipv4AddressHelper address;
    address.SetBase("10.1.1.0", "255.255.255.0");
    address.Assign(d0);

    address.SetBase("10.1.2.0", "255.255.255.0");
    address.Assign(d1);

    address.SetBase("10.1.3.0", "255.255.255.0");
    Ipv4InterfaceContainer if2 = address.Assign(d2);

    // Enable routing
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    // Application
    uint16_t port = 9;

    // Sink
    PacketSinkHelper sink("ns3::TcpSocketFactory", InetSocketAddress(Ipv4Address::GetAny(), port));
    ApplicationContainer sinkApps = sink.Install(receivers.Get(0));
    sinkApps.Start(Seconds(0.0));
    sinkApps.Stop(Seconds(10.0));

    // Sender - Note: if2.GetAddress(1) is the receiver's IP (index 1 in the interface container)
    BulkSendHelper source("ns3::TcpSocketFactory", InetSocketAddress(if2.GetAddress(1), port));
    source.SetAttribute("MaxBytes", UintegerValue(0)); // Unlimited
    ApplicationContainer sourceApps = source.Install(senders.Get(0));
    sourceApps.Start(Seconds(0.1));
    sourceApps.Stop(Seconds(10.0));

    // Tracing
    // Connect to Cwnd trace of the sender after socket creation
    Simulator::Schedule(Seconds(0.1) + MilliSeconds(1), &ConnectCwndTrace);

    Simulator::Stop(Seconds(10.0));
    Simulator::Run();
    Simulator::Destroy();

    return 0;
}
