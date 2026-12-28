I've been looking to buy e-ink tags for a while now. Since I saw someone's post that you can buy a whole box for like $2 a piece I wanted to get my own box of tags.


This December I finally decided to let it a try - found out a seller in Italy on ebay that sells those tags for $100, and aft


- Phase zero - order and delivery





NO no no no no. There is no damn way I would dissasemble 50 tags to flash OEPL firmware. 
There must be a better way. I was confirdent that I have plenty of hardware around to make it work.

- First phase - dissasembly
I'm very surprised that disassembly was the hardest part for some people <mention that video with drilling and other>. For me it was by far the easiset part - I happened to have extermely thin screen removal tools - so I was using to budge front frame and remove it, then carefully extract assembly+battery from a case. I've tried this with 4 tags, and battery never survives the removal - almost always one of the contacts dies from this operation, but those were expected for test subjects.

- Soldering
Second phase is soldering - that SWS connection was a bit confusing at first, especially when dumping firmware ( later on that ), I tried using different value capactiors, but in the end it was resolved in software. 

On the second donor - I figured out best way to handle tihs - the best way to handle this is having 90" <degree> connectors facing upwards soldered to main 6 pins ( actually I never ended up using those TX and RX ones), and two separate for power. ( those one as well). 

- 
My good old trusty Bee-programmer with 3.3v and 5v switch and reset pin. It's slow but it had never let me down, and it would not this time.


- Firmware Dump
I was looking all over github trying to find out how to dump firmware. I had tried multiple places, and in the end shamessly borrowed scripts from "https://github.com/Norcom0s/Hanshow/" person. 
They were very unreliable for me, so in order to dump memory in my case script had to read same address byte by byte at least 3 times and compare values before getting reliable dump. 

Enjoyment of waking up at 3am because hourly quota had been reset and firing up /goal to decode firmware starts round about here.


- NFC part
Tag's NFC interaction is only limited to giving you ID - I've dumped everything with my phone but that led to nowhere.
What about using mix-tape with `pn532` nfc module + ESP32 and our tag and turn this thing into an automation task rather then me tapping device ? 

At some point I had reached dead end. But there was a small hint by AI - "nfc is used mostly by inventory management software". What if we would search google play for the Hanshow sofwate ? I had 
found `Handy Link` software with latest version 3.1.2 and set google to dissasembly it. The <kotlin> part was obfuscated. What would happen if I would search for the first released version.
Success ! Version 2.1.0 had those packages in plain code, so all the system variables were named properly.

One more dead end - one more steering - what if we would search github for those variables ? Hello from our [Chinese friend](github.com/kalijerry/NFC-tools), who had just archived repo with his IOS appliation reverse engineering and has all the protocol and variables explained.

Well again no matter how much I had tried this thing was a dead end - it is not possible to update firmware using NFC, it can be used to help you talking to existing firmware ( which we use later on, but not for getting in there )

Well it was worth trying.

- OTA

Now for the fun part. Most of the firmware is already decoded, but there is no easy way how to make two badges communicate to each other. Somewhere from firmware and reading documentation we had found out that it's <value>, but we were not able to read those heartbeat pings or react to any other devices. 

This is around when more and more AI was complainin on bootloader resets and instability, most likely because of the screen connection. So my tags 2 and 3 had their screens shamelessly cut off to sacrafice further development.


Proably right about now I started using gemini models.



So again main breakout here was probably about communication speeds, it diferes for uplink and downlink.




Eureka. We can change image on the tag using OTA!
This was the true point of no return, we are almost there. 




- OTA for real
We are not finished until we have AP or Orchestrator tag that is flashed over OTA. Now that we are confident that everything almost works we can go to the final phase - flashing custom firmware.



( and that would not drain energy and die within a week or so)


# Issues & tips

- Brownouts
This was a big blocker during most of the reverse enginering process - I tried supplying external power via managed power supply, connecting different programmers.

- M1 mac is not the best tool for development
Since you dont have all the  toolset available. So it's either building every time on Github ACtions or finding linux machine. Luckily I had just moved my wife from Windows to Linux and was able to borrow her laptop for a weekend.

- Google models are great and worst at the same time
Most of the major steps were done with Gemini Neon models. 
Maybe there were great building on top of research from other models.
But they would almost always run out of limits at the worst possible time - like on the final step when you need to summarize findings. Well deepseek to the rescue, churning through the conversation directory and getting results.

- Hardware that I had found useful
