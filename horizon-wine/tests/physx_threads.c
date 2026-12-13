/* Host test for [PHYSX] (source/thread_profile.h): which modules are PhysX or
 * APEX, by the names in the logs, and the line made of their threads. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "thread_profile.h"

int main(void)
{
    struct nx_prof_physx p;
    char line[400], small[41];

    /* Mafia II (the system's 2.8.3 core), DmC (its own 2.8 build), APEX, 3.x, 4.x. */
    assert( !strcmp( nx_prof_physx_module( "PhysXCore.dll" ), "2.x" ) );
    assert( !strcmp( nx_prof_physx_module( "NTPhysX_Core_x86_r.dll" ), "2.x" ) );
    assert( !strcmp( nx_prof_physx_module( "PhysXCore64.dll" ), "2.x" ) );
    assert( !strcmp( nx_prof_physx_module( "ApexFramework_x86.dll" ), "APEX" ) );
    assert( !strcmp( nx_prof_physx_module( "APEX_Clothing_x86.dll" ), "APEX" ) );
    assert( !strcmp( nx_prof_physx_module( "PhysX3_x86.dll" ), "3.x" ) );
    assert( !strcmp( nx_prof_physx_module( "PhysX3Common_x64.dll" ), "3.x" ) );
    assert( !strcmp( nx_prof_physx_module( "PhysX_64.dll" ), "4.x+" ) );
    assert( !strcmp( nx_prof_physx_module( "PhysXCooking.dll" ), "" ) );
    assert( !strcmp( nx_prof_physx_module( "physxloader.dll" ), "" ) );
    /* Not PhysX: the exe, FMOD's mixer in it, Galaxy, the game's own modules. */
    assert( !nx_prof_physx_module( "mafia2.exe" ) );
    assert( !nx_prof_physx_module( "Galaxy.dll" ) );
    assert( !nx_prof_physx_module( "fmodex.dll" ) );
    assert( !nx_prof_physx_module( "" ) );
    /* A name longer than the buffer is cut, not overrun. */
    assert( !strcmp( nx_prof_physx_module( "PhysXCore_with_a_very_long_name_that_goes_past_the_sixty_four_bytes.dll" ),
                     "2.x" ) );

    /* Mafia II's heaviest round: seven threads in PhysXCore,
     * two busy (96w 24.8%, 100w 9.2%), the rest idle; nine requests for all
     * cores (seven threads and the main thread's two). */
    memset( &p, 0, sizeof(p) );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 96, 248 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 100, 92 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 104, 4 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 108, 0 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 112, 0 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 116, 0 );
    nx_prof_physx_add( &p, "PhysXCore.dll", "2.x", 120, 0 );
    assert( p.threads == 7 && p.permille == 344 && p.busy == 2 && p.modules == 1 && p.module[0].threads == 7 );
    nx_prof_physx_line( line, sizeof(line), &p, 9, 1 );
    assert( !strcmp( line, "[PHYSX] 7 threads start in PhysX/APEX, 0.34 cores: PhysXCore.dll (2.x) 7; busiest 96w 24.8% "
                           "100w 9.2%; asked for all cores 9 times: the core placement's (affinity-all-cores-free)" ) );
    nx_prof_physx_line( line, sizeof(line), &p, 9, 0 );
    assert( strstr( line, "; asked for all cores 9 times: pinned there, as before (affinity-all-cores-free off)" ) );

    /* DmC: APEX's four workers and the core's, a module with no generation
     * shown bare; more modules than kept count in the total only. */
    memset( &p, 0, sizeof(p) );
    nx_prof_physx_add( &p, "ApexFramework_x86.dll", "APEX", 40, 13 );
    nx_prof_physx_add( &p, "ApexFramework_x86.dll", "APEX", 44, 7 );
    nx_prof_physx_add( &p, "NTPhysX_Core_x86_r.dll", "2.x", 48, 6 );
    nx_prof_physx_add( &p, "PhysXCooking.dll", "", 52, 5 );
    nx_prof_physx_add( &p, "PhysX3_x86.dll", "3.x", 56, 30 );
    nx_prof_physx_add( &p, "ApexFramework_x86.dll", "APEX", 60, 0 );
    assert( p.threads == 6 && p.permille == 61 && p.modules == 3 && p.module[0].threads == 3 );
    assert( p.busy == 4 && p.busy_tid[3] == 52 );
    nx_prof_physx_line( line, sizeof(line), &p, 0, 1 );
    assert( !strcmp( line, "[PHYSX] 6 threads start in PhysX/APEX, 0.06 cores: ApexFramework_x86.dll (APEX) 3 "
                           "NTPhysX_Core_x86_r.dll (2.x) 1 PhysXCooking.dll 1; busiest 40w 1.3% 44w 0.7% 48w 0.6% "
                           "52w 0.5%; asked for all cores 0 times: the core placement's (affinity-all-cores-free)" ) );
    /* A short buffer is cut, never overrun. */
    memset( small, 'x', sizeof(small) );
    nx_prof_physx_line( small, 40, &p, 0, 1 );
    assert( strlen( small ) == 39 && small[40] == 'x' );
    puts( "[PHYSX]: PhysX and APEX modules by name, the line of their threads passed" );
    return 0;
}
