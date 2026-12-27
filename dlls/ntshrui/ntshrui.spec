@ stub CanShareFolder
@ stdcall -private DllCanUnloadNow()
@ stdcall -private DllGetClassObject(ptr ptr ptr)
@ stub GetLocalPathFromNetResource
@ stdcall GetLocalPathFromNetResourceA(str long ptr long ptr)
@ stdcall GetLocalPathFromNetResourceW(wstr long ptr long ptr)
@ stub GetNetResourceFromLocalPath
@ stdcall GetNetResourceFromLocalPathA(str ptr long ptr)
@ stdcall GetNetResourceFromLocalPathW(wstr ptr long ptr)
@ stub IsFolderPrivateForUser
@ stub IsPathShared
@ stdcall IsPathSharedA(str long)
@ stdcall IsPathSharedW(wstr long)
@ stub SetFolderPermissionsForSharing
@ stub ShowShareFolderUI
