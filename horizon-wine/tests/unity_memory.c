/* Smaller allocator blocks on a Unity player's command line
 * (source/games/unity_memory.h): added once for a player, not for another
 * program, not when off, not over a -memorysetup- value of the game's own,
 * and not cut short when there is no room. */
#include <assert.h>
#include <stdio.h>
#include "../source/games/unity_memory.h"

static unsigned int count( const char *text, const char *what )
{
    unsigned int n = 0;

    for (const char *at = text; (at = strstr( at, what )); at++) n++;
    return n;
}

int main(void)
{
    char command[1024], previous[1024];
    int added;

    strcpy( command, "\"Z:\\PC Games\\Gloomwood.v0.1.315.14\\Gloomwood.exe\"" );
    assert( unity_memory_append_arguments( 1, 1, command, sizeof(command), &added ) && added );
    assert( strstr( command, "Gloomwood.exe\" -memorysetup-main-allocator-block-size=4194304 " ) );
    assert( strstr( command, " -memorysetup-thread-allocator-block-size=4194304" ) );
    assert( strstr( command, " -memorysetup-gfx-main-allocator-block-size=4194304" ) );
    assert( strstr( command, " -memorysetup-gfx-thread-allocator-block-size=4194304" ) );
    /* Unity's own size for a machine under 2 GB. */
    assert( strstr( command, " -memorysetup-job-temp-allocator-block-size=262144" ) );
    assert( count( command, " -memorysetup-" ) == 5 );
    /* Once: the line now sets them. */
    strcpy( previous, command );
    assert( unity_memory_append_arguments( 1, 1, command, sizeof(command), &added ) && !added );
    assert( !strcmp( command, previous ) );

    /* A value of the game's own, quoted or in any case, leaves all to it. */
    strcpy( command, "game -screen-quality Fastest \"-MemorySetup-main-allocator-block-size=8388608\"" );
    strcpy( previous, command );
    assert( unity_memory_append_arguments( 1, 1, command, sizeof(command), &added ) && !added );
    assert( !strcmp( command, previous ) );
    /* Only at an argument's start: a value that names it is no setting. */
    strcpy( command, "game -logFile=x-memorysetup-y \"a b -memorysetup-\"" );
    assert( unity_memory_append_arguments( 1, 1, command, sizeof(command), &added ) && added );
    assert( count( command, " -memorysetup-" ) == 5 + 1 );

    /* Not a Unity player, or off (registry-fill=0): nothing. */
    strcpy( command, "game" );
    assert( unity_memory_append_arguments( 0, 1, command, sizeof(command), &added ) && !added );
    assert( unity_memory_append_arguments( 1, 0, command, sizeof(command), &added ) && !added );
    assert( !strcmp( command, "game" ) );

    /* No room: refused whole, the line as it was. */
    assert( !unity_memory_append_arguments( 1, 1, command, sizeof(unity_memory_arguments) + 3, &added ) && !added );
    assert( !strcmp( command, "game" ) );
    assert( unity_memory_append_arguments( 1, 1, command, sizeof(unity_memory_arguments) + 4, &added ) && added );
    assert( strlen( command ) == 4 + sizeof(unity_memory_arguments) - 1 );
    /* A line that fills its buffer is not read past. */
    memset( command, 'x', sizeof(command) );
    assert( !unity_memory_append_arguments( 1, 1, command, sizeof(command), &added ) && !added );
    puts( "Unity allocator blocks: added once for a player, its own values and off left alone, room checked passed" );
    return 0;
}
