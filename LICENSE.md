# Revista Gentes License Agreement for Diner Dash 2: Restaurant Rescue ARM64 Runtime

## 1. Introduction – Nature of This Agreement

This document ("Agreement") is a **hybrid legal instrument** that applies specifically to the **Diner Dash 2: Restaurant Rescue Native ARM64 Runtime, Recompilation Tools, and Eurocondes Runtime Wizard** (collectively, the "Software"), developed and published by **Eurocondes / Las Condes Cable / Revista Gentes**.

It functions simultaneously as:

- An **MIT-compatible open-source license** governing all original clean-room source code, macOS Metal/AppKit integration, static recompilation tooling, and Runtime Wizard binaries produced by Eurocondes;
- A **third-party intellectual property disclaimer and clean-room boundary** protecting the rights of **PlayFirst, Inc.** (and its successors and licensors) in *Diner Dash 2: Restaurant Rescue*;
- And a **terms of use and limitation of liability** governing the compilation and execution of the Software on Apple Silicon macOS systems.

By downloading, building, distributing, or executing the Software, you accept this Agreement. If you do not agree, you must immediately cease using the Software.

---

## 2. Ownership, Provenance, and Third-Party Rights

### 2.1 Clean-Room Runtime & Tooling
All original source code, build scripts, macOS Window/Audio/Metal integration, configuration files, and the **Eurocondes Runtime Wizard** in this repository are created and maintained by **Eurocondes**, **Las Condes Cable**, and **Revista Gentes**, the personal holdings of **ElGatoSaez / Sebastián Sáez M.** ("The Entities" / "The Authors"), building upon the open-source [recomp-kit](https://github.com/veritr1x/recomp-kit) framework (which remains governed by its own upstream MIT license and `NOTICE`).

### 2.2 PlayFirst, Inc. Intellectual Property Notice (Critical)
***Diner Dash 2: Restaurant Rescue***, including without limitation `DinerDash2.exe`, `pflib.dll`, the PlayFirst Playground SDK runtime binaries, all artwork, textures, animations, audio, music, Lua scripts, level data, trademarks, service marks, and copyrights, are the **exclusive property of PlayFirst, Inc.** (and/or its successors, affiliates, and licensors).

- **NO ORIGINAL GAME CODE OR ASSETS ARE INCLUDED:** Neither this repository, nor its release archives, nor the **Eurocondes Runtime Wizard** `.dmg` installer contain any proprietary PlayFirst executable code, DLLs, disassembled game listings, translated game C code, graphics, audio, or data assets.
- **USER-SUPPLIED INSTALLATION REQUIRED:** To generate a playable macOS application, you must supply your own **legally obtained** Windows installation of *Diner Dash 2: Restaurant Rescue*. All binary translation and linking occur locally on your own device using your own files.
- **NO AFFILIATION OR ENDORSEMENT:** Eurocondes, Las Condes Cable, Revista Gentes, and ElGatoSaez are **not affiliated with, sponsored by, or endorsed by PlayFirst, Inc.** All PlayFirst trademarks are used strictly for descriptive compatibility identification.

---

## 3. MIT License Grant (Original Clean-Room Code)

Permission is hereby granted, free of charge, to any person obtaining a copy of the original clean-room source code and associated documentation files of the Software (excluding any third-party components governed by their own respective licenses and excluding any user-supplied PlayFirst files), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

1. **Attribution & Notice Preservation:** The above copyright notice, this Agreement (including Section 2.2 regarding PlayFirst, Inc. intellectual property), and upstream `recomp-kit` notices shall be included in all copies or substantial portions of the Software.
2. **Clean-Room Redistribution Rule:** You are **strictly prohibited** from using the Software or its build tools to redistribute compiled binaries, translated C chunks, disassembled listings, or macOS `.app` bundles containing proprietary PlayFirst code or assets (`DinerDash2.exe`, `pflib.dll`, `assets/`, etc.) to third parties. Generated `Diner Dash 2.app` bundles are strictly for your own personal use from your own legally owned copy.
3. **No Endorsement:** Neither the names of Eurocondes, Las Condes Cable, Revista Gentes, ElGatoSaez, nor PlayFirst, Inc. may be used to endorse or promote products derived from this Software without prior specific written permission.

---

## 4. Disclaimer of Warranty and Limitation of Liability

**THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, TITLE, AND NON-INFRINGEMENT.**

**IN NO EVENT SHALL EUROCONDES, LAS CONDES CABLE, REVISTA GENTES, ELGATOSAEZ / SEBASTIÁN SÁEZ M., OR CONTRIBUTORS BE LIABLE FOR ANY CLAIM, DAMAGES, DATA LOSS (INCLUDING SAVEGAME FILES), OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT, OR OTHERWISE, ARISING FROM, OUT OF, OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.**

---

## 5. Geographic Basis, Governing Law, and Venue

- **Development Origin:** The Software is developed and maintained in **Chile**.
- **Governing Law:** To the extent permitted by applicable law, this Agreement shall be governed by and construed in accordance with the laws of the **Republic of Chile**, without regard to conflict of law principles.
- **Venue:** Any dispute arising out of or relating to this Agreement or the Software shall be brought exclusively before the competent courts of **Santiago, Chile**.
- **Waiver of Jury Trial:** To the maximum extent permitted by law, by using the Software you knowingly and voluntarily waive any right to a trial by jury in any action or proceeding relating to this Agreement.

---

## 6. Acceptance and Modifications

- **Acceptance:** Downloading, building, opening, or executing the Software constitutes full acceptance of this Agreement.
- **Modifications:** The Entities may update this Agreement in future releases. Continued use of updated releases constitutes acceptance of the revised terms.

---

## 7. Contact Information

For legal inquiries, licensing questions, or rights-holder notices:

**legal@gentes.cl**  
*(Las Condes Cable / Revista Gentes / Eurocondes — ElGatoSaez / Sebastián Sáez M.)*

---

## 8. Entire Agreement & Severability

This Agreement, together with the upstream MIT license and `NOTICE` of `recomp-kit`, constitutes the entire understanding regarding the Software. If any clause is held unenforceable, the remaining provisions shall continue in full force and effect.
