# RAD's binkw32.dll 1.99r (2011), as DmC ships it: its 77 exports, by the same
# ordinals (bink_exports.h). Most go straight on to RAD's DLL (main.c, the
# thunks); the ones a movie's pictures pass through are ours.
1 stdcall -norelay _BinkBufferBlit@12(long long long) thunk_BinkBufferBlit
2 stdcall -norelay _BinkBufferCheckWinPos@12(long long long) thunk_BinkBufferCheckWinPos
3 stdcall -norelay _BinkBufferClear@8(long long) thunk_BinkBufferClear
4 stdcall -norelay _BinkBufferClose@4(long) thunk_BinkBufferClose
5 stdcall -norelay _BinkBufferGetDescription@4(long) thunk_BinkBufferGetDescription
6 stdcall -norelay _BinkBufferGetError@0() thunk_BinkBufferGetError
7 stdcall -norelay _BinkBufferLock@4(long) thunk_BinkBufferLock
8 stdcall -norelay _BinkBufferOpen@16(long long long long) thunk_BinkBufferOpen
9 stdcall -norelay _BinkBufferSetDirectDraw@8(long long) thunk_BinkBufferSetDirectDraw
10 stdcall -norelay _BinkBufferSetHWND@8(long long) thunk_BinkBufferSetHWND
11 stdcall -norelay _BinkBufferSetOffset@12(long long long) thunk_BinkBufferSetOffset
12 stdcall -norelay _BinkBufferSetResolution@12(long long long) thunk_BinkBufferSetResolution
13 stdcall -norelay _BinkBufferSetScale@12(long long long) thunk_BinkBufferSetScale
14 stdcall -norelay _BinkBufferUnlock@4(long) thunk_BinkBufferUnlock
15 stdcall -norelay _BinkCheckCursor@20(long long long long long) thunk_BinkCheckCursor
16 stdcall -norelay _BinkClose@4(ptr) hybrid_BinkClose
17 stdcall -norelay _BinkCloseTrack@4(long) thunk_BinkCloseTrack
18 stdcall -norelay _BinkControlBackgroundIO@8(long long) thunk_BinkControlBackgroundIO
19 stdcall -norelay _BinkControlPlatformFeatures@8(long long) thunk_BinkControlPlatformFeatures
20 stdcall -norelay _BinkCopyToBuffer@28(ptr ptr long long long long long) hybrid_BinkCopyToBuffer
21 stdcall -norelay _BinkCopyToBufferRect@44(ptr ptr long long long long long long long long long) hybrid_BinkCopyToBufferRect
22 stdcall -norelay _BinkDDSurfaceType@4(long) thunk_BinkDDSurfaceType
23 stdcall -norelay _BinkDX8SurfaceType@4(long) thunk_BinkDX8SurfaceType
24 stdcall -norelay _BinkDX9SurfaceType@4(long) thunk_BinkDX9SurfaceType
25 stdcall -norelay _BinkDoFrame@4(ptr) hybrid_BinkDoFrame
26 stdcall -norelay _BinkDoFrameAsync@12(long long long) thunk_BinkDoFrameAsync
27 stdcall -norelay _BinkDoFrameAsyncWait@8(long long) thunk_BinkDoFrameAsyncWait
28 stdcall -norelay _BinkDoFramePlane@8(long long) thunk_BinkDoFramePlane
29 stdcall -norelay _BinkFreeGlobals@0() thunk_BinkFreeGlobals
30 stdcall -norelay _BinkGetError@0() thunk_BinkGetError
31 stdcall -norelay _BinkGetFrameBuffersInfo@8(long long) thunk_BinkGetFrameBuffersInfo
32 stdcall -norelay _BinkGetKeyFrame@12(long long long) thunk_BinkGetKeyFrame
33 stdcall -norelay _BinkGetPalette@4(long) thunk_BinkGetPalette
34 stdcall -norelay _BinkGetPlatformInfo@8(long long) thunk_BinkGetPlatformInfo
35 stdcall -norelay _BinkGetRealtime@12(long long long) thunk_BinkGetRealtime
36 stdcall -norelay _BinkGetRects@8(ptr long) hybrid_BinkGetRects
37 stdcall -norelay _BinkGetSummary@8(long long) thunk_BinkGetSummary
38 stdcall -norelay _BinkGetTrackData@8(long long) thunk_BinkGetTrackData
39 stdcall -norelay _BinkGetTrackID@8(long long) thunk_BinkGetTrackID
40 stdcall -norelay _BinkGetTrackMaxSize@8(long long) thunk_BinkGetTrackMaxSize
41 stdcall -norelay _BinkGetTrackType@8(long long) thunk_BinkGetTrackType
42 stdcall -norelay _BinkGoto@12(long long long) thunk_BinkGoto
43 stdcall -norelay _BinkIsSoftwareCursor@8(long long) thunk_BinkIsSoftwareCursor
44 stdcall -norelay _BinkLogoAddress@0() thunk_BinkLogoAddress
45 stdcall -norelay _BinkNextFrame@4(long) thunk_BinkNextFrame
46 stdcall -norelay _BinkOpen@8(str long) hybrid_BinkOpen
47 stdcall -norelay _BinkOpenDirectSound@4(long) thunk_BinkOpenDirectSound
48 stdcall -norelay _BinkOpenMiles@4(long) thunk_BinkOpenMiles
49 stdcall -norelay _BinkOpenTrack@8(long long) thunk_BinkOpenTrack
50 stdcall -norelay _BinkOpenWaveOut@4(long) thunk_BinkOpenWaveOut
51 stdcall -norelay _BinkOpenWithOptions@12(long long long) thunk_BinkOpenWithOptions
52 stdcall -norelay _BinkOpenXAudio2@4(long) thunk_BinkOpenXAudio2
53 stdcall -norelay _BinkPause@8(long long) thunk_BinkPause
54 stdcall -norelay _BinkRegisterFrameBuffers@8(ptr ptr) hybrid_BinkRegisterFrameBuffers
55 stdcall -norelay _BinkRequestStopAsyncThread@4(long) thunk_BinkRequestStopAsyncThread
56 stdcall -norelay _BinkRestoreCursor@4(long) thunk_BinkRestoreCursor
57 stdcall -norelay _BinkService@4(long) thunk_BinkService
58 stdcall -norelay _BinkSetError@4(long) thunk_BinkSetError
59 stdcall -norelay _BinkSetFileOffset@8(long long) thunk_BinkSetFileOffset
60 stdcall -norelay _BinkSetFrameRate@8(long long) thunk_BinkSetFrameRate
61 stdcall -norelay _BinkSetIO@4(long) thunk_BinkSetIO
62 stdcall -norelay _BinkSetIOSize@4(long) thunk_BinkSetIOSize
63 stdcall -norelay _BinkSetMemory@8(long long) thunk_BinkSetMemory
64 stdcall -norelay _BinkSetPan@12(long long long) thunk_BinkSetPan
65 stdcall -norelay _BinkSetSimulate@4(long) thunk_BinkSetSimulate
66 stdcall -norelay _BinkSetSoundOnOff@8(long long) thunk_BinkSetSoundOnOff
67 stdcall -norelay _BinkSetSoundSystem@8(long long) thunk_BinkSetSoundSystem
68 stdcall -norelay _BinkSetSoundTrack@8(long long) thunk_BinkSetSoundTrack
69 stdcall -norelay _BinkSetSpeakerVolumes@20(long long long long long) thunk_BinkSetSpeakerVolumes
70 stdcall -norelay _BinkSetVideoOnOff@8(long long) thunk_BinkSetVideoOnOff
71 stdcall -norelay _BinkSetVolume@12(long long long) thunk_BinkSetVolume
72 stdcall -norelay _BinkSetWillLoop@8(long long) thunk_BinkSetWillLoop
73 stdcall -norelay _BinkShouldSkip@4(long) thunk_BinkShouldSkip
74 stdcall -norelay _BinkStartAsyncThread@8(long long) thunk_BinkStartAsyncThread
75 stdcall -norelay _BinkWait@4(long) thunk_BinkWait
76 stdcall -norelay _BinkWaitStopAsyncThread@4(long) thunk_BinkWaitStopAsyncThread
77 stdcall -norelay _RADTimerRead@0() thunk_RADTimerRead
