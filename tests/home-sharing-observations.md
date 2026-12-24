# iPhone Music and Home Sharing test record

**24 December 2026 · Mac local time (UTC+03:00)**

## What the Mac returned

The saved trace shows HTTP/1.1 200 after each of the two setup requests. It does
not show what else the Mac sent. In particular, **an unrecorded body and an
empty body are different**. Neither the presence nor the absence of a body
can be established for either response.

| Setup request | Response time on the Mac | Recorded response | Headers and body |
| --- | --- | --- | --- |
| First | 01:43:27.706151 | HTTP/1.1 200 | Not recorded |
| Second | 01:43:27.722777 | HTTP/1.1 200 | Not recorded |

The trace contains no content type, content length, response bytes or other
header fields. It cannot tell us whether the two responses had identical
contents. The earlier relay's experimental replies came from the relay itself
and provide no evidence of what the Mac sent.

## Steps performed

1. Checked the running services and Bonjour records. The Mac advertised its
   own library on port 3689. The one-track ARM guest advertised **DAAP ARM Lab**
   on port 3690. The iPhone listed the lab in Music.
2. Tested the original ARM binary. The phone logged in, received two admin
   challenges during setup and never requested the database.
3. Rebuilt the lab binary to report unsupported setup explicitly. Verified
   the running binary's checksum and checked that the admin page still required
   authentication. The phone received 501 and logged out. The NAS stayed
   unchanged.
4. Checked the Mac's system log. It did not provide request and status lines
   for the test. During a separate iPhone session, observed the Mac service
   over IPv6 and retained only timestamps, request methods, paths and HTTP
   statuses. The monitor ran past its planned 75 seconds. It was stopped
   manually and the process exit was verified.
5. Compared the Mac session with the guest logs. On the Mac, the phone
   continued through Home Sharing verification, requested the database and
   received partial-content responses for the MP3. On the lab, Music stopped
   before requesting a database. The direct audio tests were separate.
6. Reviewed all 44 saved lines. There were 20 GET requests, two POST requests
   and 22 status lines. No other lines were present. Some later requests
   ran concurrently, so their ordering alone cannot reliably pair each one
   with a particular response.

## Evidence and limits

- The [Mac HTTP metadata](../out/lab/http-paths.log) contains the two setup
  observations on lines 3–6. The Mac's [system log export](../out/lab/mac-events.log)
  was empty.
- The [original guest log](../out/lab/before-setup.log) and [current guest
  log](../out/lab/console.log) cover separate lab sessions. The launcher
  overwrites the current log on restart. Files in `out/` are local and
  excluded from version control.
- The [lab notes](README.md) describe the DAAP and playback checks. This
  comparison covers the iPhone. The iPad has not been verified.

**Conclusion.** Discovery worked. The first observed difference was in setup.
The saved evidence cannot establish a successful Home Sharing response format.
