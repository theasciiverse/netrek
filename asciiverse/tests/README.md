# Test recordings

`robot-game.rec`: about a minute of the terminal client against our own
local server with pre-T robots (Play here), recorded with
`netrek-client -f`. Playback draws the whole game with no server, which
makes it the quickest drawing test:

    cd av-build/netrek && ./netrek-client -F ../../asciiverse/tests/robot-game.rec

The player is "Tester"; the recording holds only what the server sent.
