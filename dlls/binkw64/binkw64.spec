# binkw64.dll: the exports of binkw32.spec (bink_exports.h) under their
# 64-bit names, by the same ordinals. Most are a call of RAD's (main.c, fwd_*,
# 64-bit arguments as many as the 32-bit export has); the ones a movie's
# pictures pass through are ours.
1 stdcall -norelay BinkBufferBlit(int64 int64 int64) fwd_BinkBufferBlit
2 stdcall -norelay BinkBufferCheckWinPos(int64 int64 int64) fwd_BinkBufferCheckWinPos
3 stdcall -norelay BinkBufferClear(int64 int64) fwd_BinkBufferClear
4 stdcall -norelay BinkBufferClose(int64) fwd_BinkBufferClose
5 stdcall -norelay BinkBufferGetDescription(int64) fwd_BinkBufferGetDescription
6 stdcall -norelay BinkBufferGetError() fwd_BinkBufferGetError
7 stdcall -norelay BinkBufferLock(int64) fwd_BinkBufferLock
8 stdcall -norelay BinkBufferOpen(int64 int64 int64 int64) fwd_BinkBufferOpen
9 stdcall -norelay BinkBufferSetDirectDraw(int64 int64) fwd_BinkBufferSetDirectDraw
10 stdcall -norelay BinkBufferSetHWND(int64 int64) fwd_BinkBufferSetHWND
11 stdcall -norelay BinkBufferSetOffset(int64 int64 int64) fwd_BinkBufferSetOffset
12 stdcall -norelay BinkBufferSetResolution(int64 int64 int64) fwd_BinkBufferSetResolution
13 stdcall -norelay BinkBufferSetScale(int64 int64 int64) fwd_BinkBufferSetScale
14 stdcall -norelay BinkBufferUnlock(int64) fwd_BinkBufferUnlock
15 stdcall -norelay BinkCheckCursor(int64 int64 int64 int64 int64) fwd_BinkCheckCursor
16 stdcall -norelay BinkClose(ptr) hybrid_BinkClose
17 stdcall -norelay BinkCloseTrack(int64) fwd_BinkCloseTrack
18 stdcall -norelay BinkControlBackgroundIO(int64 int64) fwd_BinkControlBackgroundIO
19 stdcall -norelay BinkControlPlatformFeatures(int64 int64) fwd_BinkControlPlatformFeatures
20 stdcall -norelay BinkCopyToBuffer(ptr ptr long long long long long) hybrid_BinkCopyToBuffer
21 stdcall -norelay BinkCopyToBufferRect(ptr ptr long long long long long long long long long) hybrid_BinkCopyToBufferRect
22 stdcall -norelay BinkDDSurfaceType(int64) fwd_BinkDDSurfaceType
23 stdcall -norelay BinkDX8SurfaceType(int64) fwd_BinkDX8SurfaceType
24 stdcall -norelay BinkDX9SurfaceType(int64) fwd_BinkDX9SurfaceType
25 stdcall -norelay BinkDoFrame(ptr) hybrid_BinkDoFrame
26 stdcall -norelay BinkDoFrameAsync(int64 int64 int64) fwd_BinkDoFrameAsync
27 stdcall -norelay BinkDoFrameAsyncWait(int64 int64) fwd_BinkDoFrameAsyncWait
28 stdcall -norelay BinkDoFramePlane(int64 int64) fwd_BinkDoFramePlane
29 stdcall -norelay BinkFreeGlobals() fwd_BinkFreeGlobals
30 stdcall -norelay BinkGetError() fwd_BinkGetError
31 stdcall -norelay BinkGetFrameBuffersInfo(int64 int64) fwd_BinkGetFrameBuffersInfo
32 stdcall -norelay BinkGetKeyFrame(int64 int64 int64) fwd_BinkGetKeyFrame
33 stdcall -norelay BinkGetPalette(int64) fwd_BinkGetPalette
34 stdcall -norelay BinkGetPlatformInfo(int64 int64) fwd_BinkGetPlatformInfo
35 stdcall -norelay BinkGetRealtime(int64 int64 int64) fwd_BinkGetRealtime
36 stdcall -norelay BinkGetRects(ptr long) hybrid_BinkGetRects
37 stdcall -norelay BinkGetSummary(int64 int64) fwd_BinkGetSummary
38 stdcall -norelay BinkGetTrackData(int64 int64) fwd_BinkGetTrackData
39 stdcall -norelay BinkGetTrackID(int64 int64) fwd_BinkGetTrackID
40 stdcall -norelay BinkGetTrackMaxSize(int64 int64) fwd_BinkGetTrackMaxSize
41 stdcall -norelay BinkGetTrackType(int64 int64) fwd_BinkGetTrackType
42 stdcall -norelay BinkGoto(int64 int64 int64) fwd_BinkGoto
43 stdcall -norelay BinkIsSoftwareCursor(int64 int64) fwd_BinkIsSoftwareCursor
44 stdcall -norelay BinkLogoAddress() fwd_BinkLogoAddress
45 stdcall -norelay BinkNextFrame(int64) fwd_BinkNextFrame
46 stdcall -norelay BinkOpen(str long) hybrid_BinkOpen
47 stdcall -norelay BinkOpenDirectSound(int64) fwd_BinkOpenDirectSound
48 stdcall -norelay BinkOpenMiles(int64) fwd_BinkOpenMiles
49 stdcall -norelay BinkOpenTrack(int64 int64) fwd_BinkOpenTrack
50 stdcall -norelay BinkOpenWaveOut(int64) fwd_BinkOpenWaveOut
51 stdcall -norelay BinkOpenWithOptions(int64 int64 int64) fwd_BinkOpenWithOptions
52 stdcall -norelay BinkOpenXAudio2(int64) fwd_BinkOpenXAudio2
53 stdcall -norelay BinkPause(int64 int64) fwd_BinkPause
54 stdcall -norelay BinkRegisterFrameBuffers(ptr ptr) hybrid_BinkRegisterFrameBuffers
55 stdcall -norelay BinkRequestStopAsyncThread(int64) fwd_BinkRequestStopAsyncThread
56 stdcall -norelay BinkRestoreCursor(int64) fwd_BinkRestoreCursor
57 stdcall -norelay BinkService(int64) fwd_BinkService
58 stdcall -norelay BinkSetError(int64) fwd_BinkSetError
59 stdcall -norelay BinkSetFileOffset(int64 int64) fwd_BinkSetFileOffset
60 stdcall -norelay BinkSetFrameRate(int64 int64) fwd_BinkSetFrameRate
61 stdcall -norelay BinkSetIO(int64) fwd_BinkSetIO
62 stdcall -norelay BinkSetIOSize(int64) fwd_BinkSetIOSize
63 stdcall -norelay BinkSetMemory(int64 int64) fwd_BinkSetMemory
64 stdcall -norelay BinkSetPan(int64 int64 int64) fwd_BinkSetPan
65 stdcall -norelay BinkSetSimulate(int64) fwd_BinkSetSimulate
66 stdcall -norelay BinkSetSoundOnOff(int64 int64) fwd_BinkSetSoundOnOff
67 stdcall -norelay BinkSetSoundSystem(int64 int64) fwd_BinkSetSoundSystem
68 stdcall -norelay BinkSetSoundTrack(int64 int64) fwd_BinkSetSoundTrack
69 stdcall -norelay BinkSetSpeakerVolumes(int64 int64 int64 int64 int64) fwd_BinkSetSpeakerVolumes
70 stdcall -norelay BinkSetVideoOnOff(int64 int64) fwd_BinkSetVideoOnOff
71 stdcall -norelay BinkSetVolume(int64 int64 int64) fwd_BinkSetVolume
72 stdcall -norelay BinkSetWillLoop(int64 int64) fwd_BinkSetWillLoop
73 stdcall -norelay BinkShouldSkip(int64) fwd_BinkShouldSkip
74 stdcall -norelay BinkStartAsyncThread(int64 int64) fwd_BinkStartAsyncThread
75 stdcall -norelay BinkWait(int64) fwd_BinkWait
76 stdcall -norelay BinkWaitStopAsyncThread(int64) fwd_BinkWaitStopAsyncThread
77 stdcall -norelay RADTimerRead() fwd_RADTimerRead
