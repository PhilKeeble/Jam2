## Tweaks

need to add docs on how to use cli for mac as its embedded

Sort the docs to be better formatting and manual

gui/mainwindow keeps getting bloated as default choice, refactor again later to maintain clear ownership and divison

test benchmark, validate, stress and get logs for localhost and mac 

clear idea renamed to be more representative that its clearing the views across all sections but not track view? 

look into what python is left, cpp might still be calling some like the fuzzer

user preference schema keeps growing to account for odler profiles, make sure removed before release

maybe look at bringing track seeking back in

jamtaster didnt use GPU when it was avaialble

trimming in track view restarts track, seeking?, more daw like? 

in the 3 pooper jam, jacks wifi network caused me and james to have higher latency between eachother when it shouldnt have needed too. It should have only increased latency between jack and me for example.

## Bugs Global



## Bugs - Windows

James had a crash when switching between ethernet and wifi during a jam - fixed


There was a ghost peer after the crash that stayed on the mixer - unsure if fixed
```
There is also a separate reconnect problem: the old James identity remained as a failed “ghost” peer, repeatedly probed until the session ended. Only one peer contributed audio, so there’s no evidence of his bass being mixed twice. The restart also encountered an initial stale-control-receipt rejection before reconnecting.

My discussion priorities would be socket recovery and cleanup during interface changes, then stale-peer cleanup. For the bass specifically, matching your remembered bad moments to the timeline—and whether James heard the same distortion locally—would distinguish the clearly demonstrated network damage from the remaining capture/signal-path possibilities.
```

James had periods where the bass sounded bit crushed, but i cant identify why in the logs 

james couldnmt import a wav from moises - should be fixed

removing audio interface caused crash - fixed

Jack COmputer Crash - unsure if fixed, couldnt replicate
- be in jam
- pull headphones so that focusrite usb disconnected
- tried to close original jam but didnt fully
- opened a second jam and tried to join
- then close dialogue of first jam
- computer crash with STOP CODE. MEMORY_MANAGEMENT (0x1A)


Crash on arrangement when clicking repeats number - fixed

## Bugs - MacOS

When open it sometimes hangs

NEED TO ADD SECONDARY INPUT OPTIONS

# TEST



# DAW mode
daw functionality on the track view for splitting tracks and doing multiple takes on a track and splicing them together in a useful workflow?? 

make a new daw mode for complex editing local only, can take comps, fade, punch in, quick and not waiting on syncs etc 
keep current mode as loop and listen
look into track seeking workflows whilst syncing, same as loop workflows
make the loop start and end markers lock to bar so its cleaner perhaps 


### Sound references

https://www.youtube.com/watch?v=miTyMfxxWCo - 1:30 - heavy synth sounds 

https://www.youtube.com/watch?v=lFodQSX2i0c - first song for trap, around 8 minutes for another more dancy ekit

https://www.youtube.com/watch?v=VagWXGotYRg - metal synth sounds - 28 mins, infernal decent (first half for sick drums)

https://www.youtube.com/watch?v=_ertZZTaN3k - 4 mins in - trap


## Recovery bug

One of the metronome cases failed in the full suite sometimes because recovery was sustained and just couldnt recover. Happens in the fast profile and can lead to a situation where some peers are ok and some arent.



