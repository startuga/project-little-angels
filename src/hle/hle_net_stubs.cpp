#include "hle/hle_registry.hpp"

#include "runtime/memory.hpp"

namespace b2::hle {

namespace {

using namespace b2::rt;

void stub_ret0(CpuContext& ctx)  { ctx.x[0] = 0; }
void stub_ret_neg1(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(-1LL); }
void stub_noop(CpuContext&)      {}
void stub_friends_get_list(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<i32>(ctx.x[0], 0);  // 0 friends offline
    ctx.x[0] = 0;
}
void stub_nfp_list(CpuContext& ctx) {
    if (ctx.x[1]) mem_write<i32>(ctx.x[1], 0);  // 0 NFC devices
    ctx.x[0] = 0;
}
void stub_nfp_state(CpuContext& ctx) { ctx.x[0] = 0; }
void stub_ldn_state(CpuContext& ctx) { ctx.x[0] = 0; /* State_None */ }
void stub_ldn_make_ipv4(CpuContext& ctx) {
    const u32 ip = ((ctx.x[0] & 0xFFu) << 24) | ((ctx.x[1] & 0xFFu) << 16) |
                   ((ctx.x[2] & 0xFFu) << 8) | (ctx.x[3] & 0xFFu);
    ctx.x[0] = ip;
}

}  // namespace

void register_all_net_stubs() {
    // nn::friends (offline)
    register_import("_ZN2nn7friends10InitializeEv", &stub_noop);
    register_import("_ZN2nn7friends12UserPresenceC1Ev", &stub_noop);
    register_import("_ZN2nn7friends12UserPresence10InitializeEv", &stub_noop);
    register_import("_ZN2nn7friends12UserPresence14SetDescriptionEPKc", &stub_ret0);
    register_import("_ZN2nn7friends12UserPresence6CommitEv", &stub_ret0);
    register_import("_ZN2nn7friends6FriendC1Ev", &stub_noop);
    register_import("_ZNK2nn7friends6Friend7IsValidEv", &stub_ret0);
    register_import("_ZNK2nn7friends6Friend11GetNicknameEv", &stub_ret0);
    register_import("_ZNK2nn7friends6Friend11GetPresenceEv", &stub_ret0);
    register_import("_ZNK2nn7friends14FriendPresence30IsSamePresenceGroupApplicationEv", &stub_ret0);
    register_import("_ZN2nn7friends13GetFriendListEPiPNS0_6FriendERKNS_7account3UidEiiRKNS0_12FriendFilterE", &stub_friends_get_list);
    register_import("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEiiRKNS0_12FriendFilterE", &stub_friends_get_list);
    register_import("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE", &stub_friends_get_list);
    register_import("_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdEii", &stub_friends_get_list);
    register_import("_ZN2nn7friends25StartSendingFriendRequestERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", &stub_ret0);
    register_import("_ZN2nn7friends14AddPlayHistoryERKNS_7account3UidERKNS0_26PlayHistoryRegistrationKeyERKNS0_15InAppScreenNameESA_", &stub_ret0);
    register_import("_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb", &stub_ret0);

    // nn::nfp (Amiibo — offline)
    register_import("_ZN2nn3nfp10InitializeEv", &stub_noop);
    register_import("_ZN2nn3nfp8FinalizeEv", &stub_noop);
    register_import("_ZN2nn3nfp11ListDevicesEPNS0_12DeviceHandleEPii", &stub_nfp_list);
    register_import("_ZN2nn3nfp14GetDeviceStateERKNS0_12DeviceHandleE", &stub_nfp_state);
    register_import("_ZN2nn3nfp14StartDetectionERKNS0_12DeviceHandleE", &stub_ret0);
    register_import("_ZN2nn3nfp13StopDetectionERKNS0_12DeviceHandleE", &stub_ret0);
    register_import("_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeENS0_11MountTargetE", &stub_ret_neg1);
    register_import("_ZN2nn3nfp10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE", &stub_ret_neg1);
    register_import("_ZN2nn3nfp12GetModelInfoEPNS0_9ModelInfoERKNS0_12DeviceHandleE", &stub_ret_neg1);

    // nn::nifm (Network interface — offline)
    register_import("_ZN2nn4nifm10InitializeEv", &stub_ret0);
    register_import("_ZN2nn4nifm18IsNetworkAvailableEv", &stub_ret0);
    register_import("_ZN2nn4nifm19SetLocalNetworkModeEb", &stub_noop);
    register_import("_ZN2nn4nifm20SubmitNetworkRequestEv", &stub_noop);
    register_import("_ZN2nn4nifm20CancelNetworkRequestEv", &stub_noop);
    register_import("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", &stub_ret0);
    register_import("_ZN2nn4nifm26HandleNetworkRequestResultEv", &stub_ret_neg1);
    register_import("_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", &stub_noop);
    register_import("_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", &stub_ret_neg1);
    register_import("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", &stub_ret_neg1);
    register_import("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", &stub_ret_neg1);

    // nn::ldn (Local wireless — offline)
    register_import("_ZN2nn3ldn10InitializeEv", &stub_ret0);
    register_import("_ZN2nn3ldn8FinalizeEv", &stub_noop);
    register_import("_ZN2nn3ldn8GetStateEv", &stub_ldn_state);
    register_import("_ZN2nn3ldn15MakeIpv4AddressEhhhh", &stub_ldn_make_ipv4);
    register_import("_ZN2nn3ldn20MakeBroadcastAddressENS0_11Ipv4AddressENS0_10SubnetMaskE", &stub_ret0);
    register_import("_ZN2nn3ldn11OpenStationEv", &stub_ret_neg1);
    register_import("_ZN2nn3ldn12CloseStationEv", &stub_ret0);
    register_import("_ZN2nn3ldn15OpenAccessPointEv", &stub_ret_neg1);
    register_import("_ZN2nn3ldn16CloseAccessPointEv", &stub_ret0);
    register_import("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn16SetAdvertiseDataEPKvm", &stub_ret0);
    register_import("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", &stub_ret0);
    register_import("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", &stub_ret0);
    register_import("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", &stub_ret0);
    register_import("_ZN2nn3ldn10DisconnectEv", &stub_ret0);
    register_import("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn14DestroyNetworkEv", &stub_ret0);
    register_import("_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", &stub_ret_neg1);
    register_import("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", &stub_ret_neg1);
    register_import("_ZN2nn3ldn19GetDisconnectReasonEv", &stub_ret0);

    // nn::socket & nnsocket* & nn::ssl & nnssl* & nn::nsd (offline)
    const char* net_zero_syms[] = {
        "_ZN2nn6socket10InitializeERKNS0_6ConfigE", "_ZN2nn6socket10InitializeEPvmmi", "_ZN2nn6socket8FinalizeEv",
        "_ZN2nn6socket12GetLastErrnoEv", "_ZN2nn6socket5CloseEi", "_ZN2nn6socket12FreeAddrInfoEP8addrinfo",
        "_ZN2nn6socket8ShutdownEii", "_ZN2nn3ssl10InitializeEv", "_ZN2nn3ssl8FinalizeEv",
        "nnsslInitialize", "nnsslFinalize", "nnsslContextDestroy", "nnsslConnectionDestroy",
        "nnsocketGetLastErrno", "nnsocketSetLastErrno", "nnsocketClose", "nnsocketCancel",
    };
    for (const char* s : net_zero_syms) register_import(s, &stub_ret0);

    const char* net_neg1_syms[] = {
        "_ZN2nn6socket6SocketEiii", "_ZN2nn6socket4BindEiPK8sockaddrj", "_ZN2nn6socket7ConnectEiPK8sockaddrj",
        "_ZN2nn6socket6ListenEii", "_ZN2nn6socket6AcceptEiP8sockaddrPj", "_ZN2nn6socket4SendEiPKvmi",
        "_ZN2nn6socket4RecvEiPvmi", "_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", "_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj",
        "_ZN2nn6socket4PollEP6pollfdmi", "_ZN2nn6socket5FcntlEiiz", "_ZN2nn6socket10SetSockOptEiiiPKvj",
        "_ZN2nn6socket10GetSockOptEiiiPvPj", "_ZN2nn6socket11GetPeerNameEiP8sockaddrPj",
        "_ZN2nn6socket11GetSockNameEiP8sockaddrPj", "_ZN2nn6socket8InetAtonEPKcP7in_addr",
        "_ZN2nn6socket8InetNtopEiPKvPcj", "_ZN2nn6socket8InetPtonEiPKcPv", "_ZN2nn6socket8InetNtoaE7in_addr",
        "_ZN2nn6socket9InetHtonlEj", "_ZN2nn6socket9InetHtonsEt", "_ZN2nn6socket9InetNtohlEj", "_ZN2nn6socket9InetNtohsEt",
        "_ZN2nn6socket11GAIStrErrorEi", "_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_",
        "_ZN2nn6socket13GetHostByNameEPKc", "_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_",
        "_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", "_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE",
        "nnsocketSocket", "nnsocketBind", "nnsocketConnect", "nnsocketSend", "nnsocketRecv",
        "nnsocketPoll", "nnsocketFcntl", "nnsocketSetSockOpt", "nnsocketGetSockOpt",
        "nnsocketGetPeerName", "nnsocketGetSockName", "nnsocketInetHtons", "nnsocketInetNtohs",
        "nnsocketGetHostByNameCancel", "nnsocketRequestCancelHandle",
        "nnsslConnectionCreate", "nnsslConnectionDoHandshakeWithCertBuffer", "nnsslConnectionGetConnectionId",
        "nnsslConnectionGetVerifyCertError", "nnsslConnectionPeek", "nnsslConnectionPending",
        "nnsslConnectionRead", "nnsslConnectionSetHostName", "nnsslConnectionSetIoMode",
        "nnsslConnectionSetOption", "nnsslConnectionSetSessionCacheMode", "nnsslConnectionSetSocketDescriptor",
        "nnsslConnectionSetVerifyOption", "nnsslConnectionWrite", "nnsslContextGetContextId",
    };
    for (const char* s : net_neg1_syms) register_import(s, &stub_ret_neg1);
}

}  // namespace b2::hle
