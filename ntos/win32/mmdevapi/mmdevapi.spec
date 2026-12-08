2 stub -noname MMDEVAPI_2
3 stub -noname MMDEVAPI_3
4 stub -noname MMDEVAPI_4
5 stub -noname MMDEVAPI_5
6 stub -noname MMDEVAPI_6
7 stub -noname MMDEVAPI_7
8 stub -noname MMDEVAPI_8
9 stub -noname MMDEVAPI_9
10 stub -noname MMDEVAPI_10
11 stub -noname MMDEVAPI_11
12 stub -noname MMDEVAPI_12
13 stub -noname MMDEVAPI_13
14 stub -noname MMDEVAPI_14
15 stub -noname MMDEVAPI_15
16 stub -noname MMDEVAPI_16
17 stdcall ActivateAudioInterfaceAsync( wstr ptr ptr ptr ptr )

@ stdcall -private DllCanUnloadNow()
@ stdcall -private DllGetClassObject( ptr ptr ptr )
@ stdcall -private DllRegisterServer()
@ stdcall -private DllUnregisterServer()

##################
# Wine extensions
#
@ stdcall -private DriverProc(long long long long long)
@ stdcall -private auxMessage(long long long long long)
@ stdcall -private midMessage(long long long long long)
@ stdcall -private modMessage(long long long long long)
