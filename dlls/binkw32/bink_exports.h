/*
 * RAD's Bink exports the fork's binkw32.dll and binkw64.dll take, in the
 * order and with the ordinals of RAD's binkw32.dll 1.99r (DmC): T is handed
 * on to RAD's DLL as it is, H is ours (main.c, hybrid.h). The second value is
 * the bytes of arguments of the 32-bit stdcall export (_Name@bytes); the
 * 64-bit DLL exports the plain name with as many 64-bit arguments as the
 * 32-bit one has 32-bit ones. binkw32.spec and binkw64.spec list the same
 * (tests/check_bink_player.py), and the runtime takes a game's DLL only when
 * every export of it is here (bink_setup.h): a version with another one stays
 * RAD's. A version that adds exports adds them here, at the end.
 *
 * Copyright 2026 the Autorun fork
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef BINK_EXPORTS_H
#define BINK_EXPORTS_H

#define BINK_EXPORTS( T, H ) \
    T( BinkBufferBlit, 12 ) \
    T( BinkBufferCheckWinPos, 12 ) \
    T( BinkBufferClear, 8 ) \
    T( BinkBufferClose, 4 ) \
    T( BinkBufferGetDescription, 4 ) \
    T( BinkBufferGetError, 0 ) \
    T( BinkBufferLock, 4 ) \
    T( BinkBufferOpen, 16 ) \
    T( BinkBufferSetDirectDraw, 8 ) \
    T( BinkBufferSetHWND, 8 ) \
    T( BinkBufferSetOffset, 12 ) \
    T( BinkBufferSetResolution, 12 ) \
    T( BinkBufferSetScale, 12 ) \
    T( BinkBufferUnlock, 4 ) \
    T( BinkCheckCursor, 20 ) \
    H( BinkClose, 4 ) \
    T( BinkCloseTrack, 4 ) \
    T( BinkControlBackgroundIO, 8 ) \
    T( BinkControlPlatformFeatures, 8 ) \
    H( BinkCopyToBuffer, 28 ) \
    H( BinkCopyToBufferRect, 44 ) \
    T( BinkDDSurfaceType, 4 ) \
    T( BinkDX8SurfaceType, 4 ) \
    T( BinkDX9SurfaceType, 4 ) \
    H( BinkDoFrame, 4 ) \
    T( BinkDoFrameAsync, 12 ) \
    T( BinkDoFrameAsyncWait, 8 ) \
    T( BinkDoFramePlane, 8 ) \
    T( BinkFreeGlobals, 0 ) \
    T( BinkGetError, 0 ) \
    T( BinkGetFrameBuffersInfo, 8 ) \
    T( BinkGetKeyFrame, 12 ) \
    T( BinkGetPalette, 4 ) \
    T( BinkGetPlatformInfo, 8 ) \
    T( BinkGetRealtime, 12 ) \
    H( BinkGetRects, 8 ) \
    T( BinkGetSummary, 8 ) \
    T( BinkGetTrackData, 8 ) \
    T( BinkGetTrackID, 8 ) \
    T( BinkGetTrackMaxSize, 8 ) \
    T( BinkGetTrackType, 8 ) \
    T( BinkGoto, 12 ) \
    T( BinkIsSoftwareCursor, 8 ) \
    T( BinkLogoAddress, 0 ) \
    T( BinkNextFrame, 4 ) \
    H( BinkOpen, 8 ) \
    T( BinkOpenDirectSound, 4 ) \
    T( BinkOpenMiles, 4 ) \
    T( BinkOpenTrack, 8 ) \
    T( BinkOpenWaveOut, 4 ) \
    T( BinkOpenWithOptions, 12 ) \
    T( BinkOpenXAudio2, 4 ) \
    T( BinkPause, 8 ) \
    H( BinkRegisterFrameBuffers, 8 ) \
    T( BinkRequestStopAsyncThread, 4 ) \
    T( BinkRestoreCursor, 4 ) \
    T( BinkService, 4 ) \
    T( BinkSetError, 4 ) \
    T( BinkSetFileOffset, 8 ) \
    T( BinkSetFrameRate, 8 ) \
    T( BinkSetIO, 4 ) \
    T( BinkSetIOSize, 4 ) \
    T( BinkSetMemory, 8 ) \
    T( BinkSetPan, 12 ) \
    T( BinkSetSimulate, 4 ) \
    T( BinkSetSoundOnOff, 8 ) \
    T( BinkSetSoundSystem, 8 ) \
    T( BinkSetSoundTrack, 8 ) \
    T( BinkSetSpeakerVolumes, 20 ) \
    T( BinkSetVideoOnOff, 8 ) \
    T( BinkSetVolume, 12 ) \
    T( BinkSetWillLoop, 8 ) \
    T( BinkShouldSkip, 4 ) \
    T( BinkStartAsyncThread, 8 ) \
    T( BinkWait, 4 ) \
    T( BinkWaitStopAsyncThread, 4 ) \
    T( RADTimerRead, 0 ) \

#endif
