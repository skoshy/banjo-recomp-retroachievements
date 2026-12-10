# Third-Party Licenses and Notices

This project is licensed under the **GNU General Public License v3.0 (GPL-3.0)** (see [`LICENSE`](LICENSE)).  
It incorporates or builds against the following third-party components, whose copyright and license notices are reproduced below.

---

## 1. rcheevos

- **Location:** `thirdparty/rcheevos` (git submodule, statically linked into `bk_retroachievements_extlib`)
- **Upstream:** <https://github.com/RetroAchievements/rcheevos>
- **License:** MIT License

```text
MIT License

Copyright (c) 2018 RetroAchievements.org

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 2. Aladdin Enterprises MD5 (bundled inside rcheevos)

- **Location:** `thirdparty/rcheevos/src/rhash/md5.h`, `thirdparty/rcheevos/src/rhash/md5.c` (compiled as part of `rcheevos`)
- **License:** zlib License

```text
  Copyright (C) 1999, 2002 Aladdin Enterprises.  All rights reserved.
  (md5.c: Copyright (C) 1999, 2000, 2002 Aladdin Enterprises.  All rights reserved.)

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.

  L. Peter Deutsch
  ghost@aladdin.com
```

---

## 3. stb_image

- **Location:** `thirdparty/stb/stb_image.h` (vendored single-header library)
- **Upstream:** <https://github.com/nothings/stb>
- **License:** Dual-licensed under MIT License or Public Domain (Unlicense)

```text
MIT License
Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 4. RT64 Extended GBI Header

- **Location:** `include/rt64_extended_gbi.h` (included via `BKRecompModTemplate`)
- **Upstream:** <https://github.com/rt64/rt64>
- **License:** MIT License

```text
MIT License

Copyright (c) 2024 RT64 Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 5. BKRecompModTemplate

- **Location:** `Makefile`, `mod.ld`, `include/modding.h`, `include/bkrecomp_api.h`, `include/recompconfig.h`, `include/recompdata.h`, `include/recompui.h`, `include/recompui_event_structs.h`, `include/recomputils.h`
- **Upstream:** <https://github.com/BanjoRecomp/BKRecompModTemplate>
- **License:** CC0 1.0 Universal (Public Domain Dedication)

---

## 6. BanjoRecompSyms

- **Location:** `BanjoRecompSyms` (git submodule)
- **Upstream:** <https://github.com/BanjoRecomp/BanjoRecompSyms>
- **License:** CC0 1.0 Universal (see `BanjoRecompSyms/LICENSE`)

---

## 7. Banjo-Kazooie Decompilation (`bk-decomp`)

- **Location:** `bk-decomp` (git submodule, used for compile-time symbol/type headers)
- **Upstream:** <https://gitlab.com/banjo.decomp/banjo-kazooie>
- **License:** CC0 1.0 Universal (see `bk-decomp/LICENSE`)
- **Note:** Pursuant to Section 4(c) of CC0 1.0 Universal, the `bk-decomp` maintainers disclaim responsibility for clearing third-party rights in legacy SDK headers (such as `bk-decomp/include/2.0L/PR/`). No proprietary SGI/Nintendo source or object code is copied into or linked by this repository; the MIPS mod compiles with `-nostdlib` and `--unresolved-symbols=ignore-all` for runtime resolution by Banjo: Recompiled.

---

## 8. System / Dynamically Linked Libraries

- **libcurl** (Linux and macOS, dynamically linked): Licensed under the curl License (MIT-style permissive license). On modern Linux distributions (such as Ubuntu 24.04), `libcurl` links against OpenSSL 3.x (Apache License 2.0, compatible with GPL-3.0). On macOS, `libcurl` is provided by the Apple macOS SDK as a System Library under GPL-3.0 Section 1.
- **WinHTTP** (`winhttp.dll`, Windows, dynamically linked): Windows OS System Library under GPL-3.0 Section 1.
