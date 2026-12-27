# The ordinals are Windows 7's: its Date and Time asks for some by number.
1 stub fnW32TmI_ScSetServiceBits
2 stub fnW32TmRegisterServiceCtrlHandlerEx
3 stub fnW32TmSetServiceStatus
4 stub DllInstall
5 stub DllRegisterServer
6 stub DllUnregisterServer
7 stdcall SvchostEntry_W32Time(long ptr)
8 stub SvchostPushServiceGlobals
9 stub TimeProvClose
10 stub TimeProvCommand
11 stub TimeProvOpen
12 stdcall W32TimeBufferFree(ptr)
13 stub W32TimeDcPromo
14 stub W32TimeDeleteConfig
15 stub W32TimeGetNetlogonServiceBits
16 stub W32TimeLog
17 stdcall W32TimeQueryConfig(long ptr ptr ptr)
18 stub W32TimeQueryConfiguration
19 stub W32TimeQueryHardwareProviderStatus
20 stdcall W32TimeQueryNTPProviderStatus(wstr long wstr ptr)
21 stub W32TimeQueryNtpProviderConfiguration
22 stub W32TimeQuerySource
23 stdcall W32TimeQueryStatus(wstr ptr)
24 stdcall W32TimeSetConfig(long long ptr long)
25 stdcall W32TimeSyncNow(wstr long long)
26 stub W32TimeVerifyJoinConfig
27 stub W32TimeVerifyUnjoinConfig
28 stdcall W32TmServiceMain(long ptr) SvchostEntry_W32Time
