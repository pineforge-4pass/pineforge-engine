// Live adapter state retirement: the transcript digests test_adapter_live_state_equivalence
// pins, harvested on engine be372243 (the lane's base: every placement row
// retained, pineforge-source-adapter/v3) by that TU compiled with
// -DPINEFORGE_V19E_HARVEST. Generated data: rebuild it the same way, never by
// hand. Included inside that TU's anonymous namespace. One configuration
// (reversals seed 3246599) ended in the kernel's own "native current evaluated
// allowance mismatch" failure on the base too, and the failure was part of
// what its transcript pinned, until the current execution order correction: the kernel now
// refuses the current execution that failed (a request bound to a host
// roster), and the run completes.
//
// Cached views and carried bindings re-pinned every value once, on its tree: the adapter re-issues
// with a carried binding (ReplaceOptions::keep_binding), so the kernel records
// no CloseBoundEvent where a re-issued exit's position has not moved -- and
// those events are part of the transcript. The same TU with every re-issue a
// plain replace reproduces every value below's old one exactly, and
// test_adapter_reissue_binding holds the two runs' transcripts equal with the
// CloseBoundEvents left out; the trades, commands and rows placed in each
// label are unchanged.
#pragma once

// K-IDX Option A re-pins the v19 transcript digests once for the script/input coordinate fold.
//
// Intrabar margin checks re-harvested three values the same way, on its tree:
// reversals seeds 1570935, 2827683 and 3456057, the leveraged (margin 25,
// default 700 %) configurations whose openings breach on their own entry bar.
// on_applied now admits the kernel's post-fill margin point there
// (TradingView's rule: tests/fixtures/margin_entry_bar), so each books that
// margin call on the entry bar instead of a bar later; the other 105 values
// are unchanged.
//
// Post-fill margin checks re-harvested five more the same way, on its tree, each
// a leveraged configuration whose margin call moves onto the bar its fill was
// on, or is re-sized there on the book that fill left -- TradingView's rule on
// its tapes (tests/fixtures/margin_entry_bar/pm2-*):
//   chains seed 1570937: a limit long filled on its way down is called on its
//     own bar at the low (46 @106 on bar 25, a bar earlier) -- the kernel's
//     post-fill point now measures from the fill's own waypoint;
//   chains seed 2199311 and reversals seed 2199309 (process_orders_on_close),
//   reversals seed 1570935 (adds to a carried book) and reversals seed 314187
//   (calc_on_order_fills; its trades are unchanged, one more request placed):
//     the adapter now admits the post-fill point on those fills' bars.
// The other 103 values are unchanged.

// Pending-entry order handling re-harvested it the same way on its tree (29 of 108 digests
// move; see the lane's hash commit for why each moves).
// Current execution order corrections move 16 of 108 digests (integrated source rules: the behaviour half of
// the lane's hash commit 9f7a025c, which says why each moves; harvested the
// same way on the integrated tree, every value equal to the lane's):
//   reversals seed 104729: 8320704943709246891 -> 17062111550189209216 (131 trades, 397 commands, 426 rows placed -> 131 trades, 397 commands, 431 rows placed)
//   reversals seed 314187: 9660742953292018077 -> 4920319354091947109 (208 trades, 684 commands, 653 rows placed -> 208 trades, 684 commands, 651 rows placed)
//   reversals seed 628374: 1718744356722272312 -> 12651613190033426865 (138 trades, 410 commands, 393 rows placed -> 138 trades, 410 commands, 399 rows placed)
//   reversals seed 1152019: 6104491581818825501 -> 4811666956682998059 (145 trades, 386 commands, 411 rows placed -> 151 trades, 397 commands, 409 rows placed)
//   reversals seed 1675664: 9695271777348687666 -> 15023244533711012002 (125 trades, 398 commands, 400 rows placed -> 124 trades, 398 commands, 405 rows placed)
//   reversals seed 1780393: 3952138674949420146 -> 3425020382181293193 (197 trades, 704 commands, 645 rows placed -> 196 trades, 702 commands, 629 rows placed)
//   reversals seed 2199309: 12243088919143375019 -> 12203651668804466516 (126 trades, 398 commands, 370 rows placed -> 127 trades, 398 commands, 375 rows placed)
//   reversals seed 2722954: 1694449538189143220 -> 4868757197565921069 (150 trades, 390 commands, 419 rows placed -> 150 trades, 390 commands, 428 rows placed)
//   reversals seed 3246599: 15380097802441451398 -> 14261337452491704800 (135 trades, 415 commands, 422 rows placed, error: native current evaluated allowance mismatch -> 156 trades, 469 commands, 484 rows placed)
//   reversals seed 3770244: 17742628010123667157 -> 16581004868667265691 (53 trades, 339 commands, 239 rows placed -> 53 trades, 339 commands, 245 rows placed)
//   brackets seed 314188: 10835407349126156117 -> 11664346520909115979 (147 trades, 866 commands, 1036 rows placed -> 145 trades, 850 commands, 981 rows placed)
//   brackets seed 1780394: 11565075807030336076 -> 1550055039614354387 (95 trades, 697 commands, 696 rows placed -> 95 trades, 697 commands, 705 rows placed)
//   brackets seed 3246600: 8662530819297017027 -> 2136070886124345893 (132 trades, 700 commands, 868 rows placed -> 115 trades, 657 commands, 847 rows placed)
//   chains seed 314189: 10134000431367652603 -> 5640170146031748940 (107 trades, 526 commands, 444 rows placed -> 107 trades, 526 commands, 454 rows placed)
//   chains seed 1780395: 632278533107602324 -> 11993708214650334332 (82 trades, 480 commands, 426 rows placed -> 82 trades, 480 commands, 436 rows placed)
//   chains seed 3246601: 17544117140908072910 -> 17828078233634427072 (98 trades, 485 commands, 468 rows placed -> 98 trades, 485 commands, 466 rows placed)
// Source hash cleanup moves 96 of 108 digests (integrated source rules: the behaviour half of its hash
// step ab297364, harvested on the integrated tree with this TU's own switch;
// the transcript holds no hash value): P10 moves the trades of configurations
// with a FIFO exit from one of several entries, E19 the excursion fields every
// closed trade folds:
//   reversals seed 104729: 17062111550189209216 -> 14377401231487041547 (an earlier pick had moved it too) (reversals seed 104729, 131 trades, 397 commands, 431 rows placed -> reversals seed 104729, 131 trades, 397 commands, 435 rows placed)
//   reversals seed 209458: 3937583110602879389 -> 8277084373591058696 (reversals seed 209458, 126 trades, 382 commands, 409 rows placed -> reversals seed 209458, 123 trades, 379 commands, 419 rows placed)
//   reversals seed 314187: 9508064597864072295 -> 2936193272230691901 (an earlier pick had moved it too) (reversals seed 314187, 208 trades, 684 commands, 652 rows placed -> reversals seed 314187, 168 trades, 628 commands, 582 rows placed)
//   reversals seed 418916: 14691229822702022375 -> 6549991687676950761 (reversals seed 418916, 105 trades, 378 commands, 361 rows placed -> reversals seed 418916, 107 trades, 381 commands, 383 rows placed)
//   reversals seed 523645: 201369272286234124 -> 9953188267307049090 (reversals seed 523645, 104 trades, 417 commands, 357 rows placed -> reversals seed 523645, 104 trades, 417 commands, 379 rows placed)
//   reversals seed 628374: 12651613190033426865 -> 16185846816223020088 (an earlier pick had moved it too) (reversals seed 628374, 138 trades, 410 commands, 399 rows placed -> reversals seed 628374, 126 trades, 412 commands, 399 rows placed)
//   reversals seed 733103: 10868119957001212051 -> 4216355035770739779 (reversals seed 733103, 139 trades, 386 commands, 404 rows placed -> reversals seed 733103, 138 trades, 387 commands, 413 rows placed)
//   reversals seed 837832: 15494092140752158088 -> 6363178433100572906 (reversals seed 837832, 91 trades, 401 commands, 332 rows placed -> reversals seed 837832, 91 trades, 401 commands, 366 rows placed)
//   reversals seed 942561: 5702736951683229543 -> 1473820887994227184 (reversals seed 942561, 98 trades, 408 commands, 356 rows placed -> reversals seed 942561, 98 trades, 408 commands, 366 rows placed)
//   reversals seed 1047290: 10200415260680638236 -> 9193554944507238062 (reversals seed 1047290, 134 trades, 402 commands, 393 rows placed -> reversals seed 1047290, 133 trades, 395 commands, 392 rows placed)
//   reversals seed 1152019: 4811666956682998059 -> 6981925030785360377 (an earlier pick had moved it too) (reversals seed 1152019, 151 trades, 397 commands, 409 rows placed -> reversals seed 1152019, 151 trades, 397 commands, 421 rows placed)
//   reversals seed 1256748: 9826242374101611623 -> 5305403161869337627 (reversals seed 1256748, 118 trades, 402 commands, 362 rows placed -> reversals seed 1256748, 118 trades, 402 commands, 374 rows placed)
//   reversals seed 1361477: 4883135135199369800 -> 9475766261620659540 (reversals seed 1361477, 105 trades, 413 commands, 349 rows placed -> reversals seed 1361477, 106 trades, 411 commands, 389 rows placed)
//   reversals seed 1466206: 6980972530369447172 -> 4927715982682604365 (reversals seed 1466206, 151 trades, 372 commands, 393 rows placed -> reversals seed 1466206, 151 trades, 372 commands, 413 rows placed)
//   reversals seed 1570935: 17000758005854428354 -> 12202956723937736421 (an earlier pick had moved it too) (reversals seed 1570935, 92 trades, 362 commands, 329 rows placed -> reversals seed 1570935, 69 trades, 344 commands, 273 rows placed)
//   reversals seed 1675664: 15023244533711012002 -> 1308277235911883001 (an earlier pick had moved it too) (reversals seed 1675664, 124 trades, 398 commands, 405 rows placed -> reversals seed 1675664, 118 trades, 389 commands, 409 rows placed)
//   reversals seed 1780393: 3425020382181293193 -> 15749505417408196912 (an earlier pick had moved it too) (reversals seed 1780393, 196 trades, 702 commands, 629 rows placed -> reversals seed 1780393, 196 trades, 702 commands, 665 rows placed)
//   reversals seed 1885122: 4513324373166417315 -> 16795999522017645296 (reversals seed 1885122, 113 trades, 393 commands, 388 rows placed -> reversals seed 1885122, 127 trades, 396 commands, 391 rows placed)
//   reversals seed 1989851: 18393465585117555058 -> 6779215636140632786 (reversals seed 1989851, 180 trades, 430 commands, 448 rows placed -> reversals seed 1989851, 173 trades, 429 commands, 449 rows placed)
//   reversals seed 2094580: 6120235323624511436 -> 15115396572137765888 (reversals seed 2094580, 92 trades, 384 commands, 340 rows placed -> reversals seed 2094580, 92 trades, 384 commands, 350 rows placed)
//   reversals seed 2199309: 9639971099840596709 -> 1053394249578594394 (an earlier pick had moved it too) (reversals seed 2199309, 127 trades, 398 commands, 375 rows placed -> reversals seed 2199309, 124 trades, 398 commands, 378 rows placed)
//   reversals seed 2304038: 7979846979225294549 -> 314047600622510661 (reversals seed 2304038, 149 trades, 412 commands, 418 rows placed -> reversals seed 2304038, 149 trades, 412 commands, 440 rows placed)
//   reversals seed 2408767: 16092912242308174488 -> 3946903920860189031 (reversals seed 2408767, 139 trades, 415 commands, 404 rows placed -> reversals seed 2408767, 138 trades, 418 commands, 417 rows placed)
//   reversals seed 2513496: 1517737495207721277 -> 8490080330531136220 (reversals seed 2513496, 110 trades, 390 commands, 394 rows placed -> reversals seed 2513496, 103 trades, 392 commands, 393 rows placed)
//   reversals seed 2618225: 1610718425964291349 -> 12238138393722192163 (reversals seed 2618225, 105 trades, 411 commands, 371 rows placed -> reversals seed 2618225, 105 trades, 411 commands, 399 rows placed)
//   reversals seed 2722954: 4868757197565921069 -> 2863182994793154059 (an earlier pick had moved it too) (reversals seed 2722954, 150 trades, 390 commands, 428 rows placed -> reversals seed 2722954, 152 trades, 394 commands, 448 rows placed)
//   reversals seed 2827683: 13294227884245356190 -> 13953002312094633174 (an earlier pick had moved it too) (reversals seed 2827683, 48 trades, 347 commands, 215 rows placed -> reversals seed 2827683, 48 trades, 347 commands, 229 rows placed)
//   reversals seed 2932412: 8135938306046315211 -> 12936186547753035500 (reversals seed 2932412, 96 trades, 360 commands, 318 rows placed -> reversals seed 2932412, 96 trades, 360 commands, 330 rows placed)
//   reversals seed 3037141: 9738428349677663372 -> 11138119210196651599 (reversals seed 3037141, 114 trades, 405 commands, 377 rows placed -> reversals seed 3037141, 118 trades, 408 commands, 398 rows placed)
//   reversals seed 3141870: 2670083654842814989 -> 11186738496014205060 (reversals seed 3141870, 66 trades, 332 commands, 248 rows placed -> reversals seed 3141870, 116 trades, 402 commands, 404 rows placed)
//   reversals seed 3246599: 14261337452491704800 -> 7365380738509267810 (an earlier pick had moved it too) (reversals seed 3246599, 156 trades, 469 commands, 484 rows placed -> reversals seed 3246599, 147 trades, 455 commands, 507 rows placed)
//   reversals seed 3351328: 14583498249706098574 -> 8856317689282633932 (reversals seed 3351328, 108 trades, 414 commands, 345 rows placed -> reversals seed 3351328, 108 trades, 414 commands, 363 rows placed)
//   reversals seed 3456057: 7833467542887485857 -> 1680641833169632427 (an earlier pick had moved it too) (reversals seed 3456057, 87 trades, 373 commands, 334 rows placed -> reversals seed 3456057, 87 trades, 373 commands, 350 rows placed)
//   reversals seed 3560786: 14092552094636276530 -> 17785508903938760497 (reversals seed 3560786, 147 trades, 413 commands, 444 rows placed -> reversals seed 3560786, 147 trades, 397 commands, 435 rows placed)
//   reversals seed 3665515: 4203447471686931733 -> 17135221856069256209 (reversals seed 3665515, 133 trades, 394 commands, 397 rows placed -> reversals seed 3665515, 132 trades, 392 commands, 402 rows placed)
//   reversals seed 3770244: 16581004868667265691 -> 16348052548195448490 (an earlier pick had moved it too) (reversals seed 3770244, 53 trades, 339 commands, 245 rows placed -> reversals seed 3770244, 53 trades, 339 commands, 267 rows placed)
//   brackets seed 104730: 5125743962394059998 -> 14413849309182271769
//   brackets seed 209459: 3732927941814356572 -> 17836979205695001440 (brackets seed 209459, 77 trades, 487 commands, 551 rows placed -> brackets seed 209459, 76 trades, 487 commands, 569 rows placed)
//   brackets seed 314188: 11664346520909115979 -> 6185985077652624317 (an earlier pick had moved it too) (brackets seed 314188, 145 trades, 850 commands, 981 rows placed -> brackets seed 314188, 144 trades, 818 commands, 919 rows placed)
//   brackets seed 523646: 12564349532258145101 -> 10672250305191215856
//   brackets seed 628375: 16592088247586231707 -> 1855891803821441106 (brackets seed 628375, 100 trades, 536 commands, 662 rows placed -> brackets seed 628375, 101 trades, 524 commands, 724 rows placed)
//   brackets seed 733104: 9284251268869981574 -> 12279391351944236297 (brackets seed 733104, 91 trades, 534 commands, 668 rows placed -> brackets seed 733104, 91 trades, 520 commands, 628 rows placed)
//   brackets seed 942562: 15132040098433212256 -> 7040999793872498538
//   brackets seed 1047291: 9624518409170657431 -> 14314528608775687405 (brackets seed 1047291, 86 trades, 468 commands, 526 rows placed -> brackets seed 1047291, 85 trades, 468 commands, 547 rows placed)
//   brackets seed 1152020: 15597660030609647223 -> 13142231282207717561 (brackets seed 1152020, 80 trades, 487 commands, 637 rows placed -> brackets seed 1152020, 76 trades, 478 commands, 687 rows placed)
//   brackets seed 1466207: 6438015927310529334 -> 16303049545172805242 (brackets seed 1466207, 72 trades, 568 commands, 577 rows placed -> brackets seed 1466207, 70 trades, 568 commands, 669 rows placed)
//   brackets seed 1570936: 17986613720295818227 -> 8808473759868459315 (brackets seed 1570936, 69 trades, 475 commands, 535 rows placed -> brackets seed 1570936, 69 trades, 475 commands, 647 rows placed)
//   brackets seed 1780394: 1550055039614354387 -> 5435028051816123314 (an earlier pick had moved it too)
//   brackets seed 1885123: 2015779222221407240 -> 355520822114888679 (brackets seed 1885123, 90 trades, 542 commands, 587 rows placed -> brackets seed 1885123, 89 trades, 542 commands, 583 rows placed)
//   brackets seed 1989852: 1872777722679096721 -> 5402310364412118994 (brackets seed 1989852, 88 trades, 514 commands, 572 rows placed -> brackets seed 1989852, 89 trades, 505 commands, 639 rows placed)
//   brackets seed 2304039: 1455827488198344686 -> 15236878832940726852 (brackets seed 2304039, 92 trades, 524 commands, 594 rows placed -> brackets seed 2304039, 94 trades, 577 commands, 623 rows placed)
//   brackets seed 2408768: 11979119011511214626 -> 4629113575017480307 (brackets seed 2408768, 94 trades, 559 commands, 694 rows placed -> brackets seed 2408768, 78 trades, 528 commands, 676 rows placed)
//   brackets seed 2618226: 10830766203810780391 -> 14075994758817023751
//   brackets seed 2722955: 6172869291970139916 -> 4051940090401488259 (brackets seed 2722955, 85 trades, 503 commands, 661 rows placed -> brackets seed 2722955, 97 trades, 510 commands, 704 rows placed)
//   brackets seed 2827684: 9104251795068008494 -> 11315777065199433571 (brackets seed 2827684, 74 trades, 506 commands, 570 rows placed -> brackets seed 2827684, 93 trades, 530 commands, 631 rows placed)
//   brackets seed 3037142: 6708847418396898846 -> 9921951745340606853
//   brackets seed 3141871: 7906131650209684341 -> 5531345307764558073 (brackets seed 3141871, 101 trades, 537 commands, 653 rows placed -> brackets seed 3141871, 101 trades, 537 commands, 665 rows placed)
//   brackets seed 3246600: 2136070886124345893 -> 13285723008256739950 (an earlier pick had moved it too) (brackets seed 3246600, 115 trades, 657 commands, 847 rows placed -> brackets seed 3246600, 115 trades, 657 commands, 863 rows placed)
//   brackets seed 3560787: 6178143291077411923 -> 5589169095865416088 (brackets seed 3560787, 107 trades, 521 commands, 634 rows placed -> brackets seed 3560787, 101 trades, 500 commands, 583 rows placed)
//   brackets seed 3665516: 11302959202215131177 -> 3100862192505875197 (brackets seed 3665516, 86 trades, 536 commands, 566 rows placed -> brackets seed 3665516, 92 trades, 571 commands, 626 rows placed)
//   chains seed 104731: 11244999202114714137 -> 11442749230602752319 (bisected by pick: H-THIN's source on K-OCA-KEEP's tip gives the lane's own value, on PAR-ORDERS' E14 commit a6e6a005 this one -- P10's path meets E14's pending-entry trail) (chains seed 104731, 59 trades, 301 commands, 286 rows placed -> chains seed 104731, 67 trades, 318 commands, 355 rows placed)
//   chains seed 209460: 11413128619516782387 -> 973054536545442904 (an earlier pick had moved it too) (chains seed 209460, 85 trades, 390 commands, 386 rows placed -> chains seed 209460, 66 trades, 384 commands, 419 rows placed)
//   chains seed 314189: 5640170146031748940 -> 3920721464232107171 (an earlier pick had moved it too) (chains seed 314189, 107 trades, 526 commands, 454 rows placed -> chains seed 314189, 62 trades, 465 commands, 490 rows placed)
//   chains seed 418918: 3121930092179333450 -> 13576086977686921552 (chains seed 418918, 45 trades, 312 commands, 299 rows placed -> chains seed 418918, 44 trades, 293 commands, 349 rows placed)
//   chains seed 523647: 165784926829741990 -> 13312605232919440966 (bisected by pick: H-THIN's source on K-OCA-KEEP's tip gives the lane's own value, on PAR-ORDERS' E14 commit a6e6a005 this one -- P10's path meets E14's pending-entry trail) (chains seed 523647, 61 trades, 322 commands, 329 rows placed -> chains seed 523647, 47 trades, 314 commands, 327 rows placed)
//   chains seed 628376: 10122741367483366791 -> 6547333340447752844 (an earlier pick had moved it too) (chains seed 628376, 90 trades, 358 commands, 415 rows placed -> chains seed 628376, 73 trades, 342 commands, 367 rows placed)
//   chains seed 733105: 13574785125744972298 -> 3389962382455065848 (an earlier pick had moved it too) (chains seed 733105, 88 trades, 351 commands, 318 rows placed -> chains seed 733105, 65 trades, 369 commands, 421 rows placed)
//   chains seed 837834: 10108332716913767868 -> 10071629273929733187 (chains seed 837834, 64 trades, 359 commands, 358 rows placed -> chains seed 837834, 60 trades, 368 commands, 418 rows placed)
//   chains seed 942563: 12836024126514275333 -> 15248982654499518174 (an earlier pick had moved it too) (chains seed 942563, 59 trades, 341 commands, 322 rows placed -> chains seed 942563, 56 trades, 343 commands, 361 rows placed)
//   chains seed 1047292: 16444976724508807594 -> 6473049927299403237 (an earlier pick had moved it too) (chains seed 1047292, 64 trades, 343 commands, 341 rows placed -> chains seed 1047292, 34 trades, 363 commands, 400 rows placed)
//   chains seed 1152021: 6715343122935757718 -> 5657155561465537738 (an earlier pick had moved it too) (chains seed 1152021, 70 trades, 342 commands, 384 rows placed -> chains seed 1152021, 64 trades, 338 commands, 409 rows placed)
//   chains seed 1256750: 12725802557554099964 -> 140926706188109974 (chains seed 1256750, 65 trades, 319 commands, 302 rows placed -> chains seed 1256750, 64 trades, 314 commands, 315 rows placed)
//   chains seed 1361479: 1798455623603086886 -> 1884320088982623449 (chains seed 1361479, 64 trades, 312 commands, 323 rows placed -> chains seed 1361479, 65 trades, 309 commands, 326 rows placed)
//   chains seed 1466208: 9973593188851025006 -> 17488515754754645248 (an earlier pick had moved it too) (chains seed 1466208, 73 trades, 382 commands, 338 rows placed -> chains seed 1466208, 78 trades, 390 commands, 407 rows placed)
//   chains seed 1570937: 16038855060654239956 -> 8944738996467660919 (an earlier pick had moved it too) (chains seed 1570937, 90 trades, 366 commands, 370 rows placed -> chains seed 1570937, 68 trades, 353 commands, 354 rows placed)
//   chains seed 1675666: 4161494051921551918 -> 3579325126147100396 (an earlier pick had moved it too) (chains seed 1675666, 64 trades, 321 commands, 339 rows placed -> chains seed 1675666, 64 trades, 314 commands, 355 rows placed)
//   chains seed 1780395: 11993708214650334332 -> 17646633536556052253 (an earlier pick had moved it too) (chains seed 1780395, 82 trades, 480 commands, 436 rows placed -> chains seed 1780395, 67 trades, 438 commands, 465 rows placed)
//   chains seed 1885124: 8033768331525115464 -> 7799970005878023626 (chains seed 1885124, 66 trades, 360 commands, 304 rows placed -> chains seed 1885124, 62 trades, 362 commands, 378 rows placed)
//   chains seed 1989853: 8033691744657508662 -> 3042300852731654308 (chains seed 1989853, 73 trades, 353 commands, 373 rows placed -> chains seed 1989853, 75 trades, 350 commands, 372 rows placed)
//   chains seed 2094582: 10675979410645833515 -> 9104693962049720988 (an earlier pick had moved it too) (chains seed 2094582, 75 trades, 321 commands, 355 rows placed -> chains seed 2094582, 37 trades, 310 commands, 353 rows placed)
//   chains seed 2199311: 13103985213974940416 -> 3043920897357867824 (an earlier pick had moved it too) (chains seed 2199311, 54 trades, 326 commands, 285 rows placed -> chains seed 2199311, 56 trades, 321 commands, 327 rows placed)
//   chains seed 2304040: 9463870180619581974 -> 17550770482504522165 (an earlier pick had moved it too) (chains seed 2304040, 81 trades, 342 commands, 353 rows placed -> chains seed 2304040, 61 trades, 330 commands, 349 rows placed)
//   chains seed 2408769: 1057624106564667840 -> 10315907993814478663 (chains seed 2408769, 67 trades, 347 commands, 374 rows placed -> chains seed 2408769, 62 trades, 349 commands, 378 rows placed)
//   chains seed 2513498: 1646636678506043505 -> 11887874226824834835 (an earlier pick had moved it too) (chains seed 2513498, 66 trades, 336 commands, 332 rows placed -> chains seed 2513498, 50 trades, 344 commands, 365 rows placed)
//   chains seed 2618227: 15055331467095475975 -> 8569167112979511745 (an earlier pick had moved it too) (chains seed 2618227, 65 trades, 336 commands, 331 rows placed -> chains seed 2618227, 51 trades, 339 commands, 386 rows placed)
//   chains seed 2722956: 18266136563684836716 -> 1052992062651979911 (an earlier pick had moved it too) (chains seed 2722956, 62 trades, 345 commands, 344 rows placed -> chains seed 2722956, 59 trades, 355 commands, 422 rows placed)
//   chains seed 2827685: 16845310385882942743 -> 18246893670312018403 (chains seed 2827685, 57 trades, 337 commands, 325 rows placed -> chains seed 2827685, 54 trades, 342 commands, 370 rows placed)
//   chains seed 2932414: 6451466112212038981 -> 16270472390219306311 (an earlier pick had moved it too) (chains seed 2932414, 65 trades, 350 commands, 330 rows placed -> chains seed 2932414, 62 trades, 336 commands, 373 rows placed)
//   chains seed 3037143: 6296605148496367564 -> 14669408219364885155 (an earlier pick had moved it too) (chains seed 3037143, 81 trades, 324 commands, 328 rows placed -> chains seed 3037143, 61 trades, 344 commands, 412 rows placed)
//   chains seed 3141872: 18120582394174365029 -> 4441359501225912121 (chains seed 3141872, 82 trades, 355 commands, 349 rows placed -> chains seed 3141872, 59 trades, 364 commands, 395 rows placed)
//   chains seed 3246601: 17828078233634427072 -> 4493812043353694436 (an earlier pick had moved it too) (chains seed 3246601, 98 trades, 485 commands, 466 rows placed -> chains seed 3246601, 73 trades, 444 commands, 515 rows placed)
//   chains seed 3351330: 9531902743311875506 -> 10753585802392999956 (an earlier pick had moved it too) (chains seed 3351330, 60 trades, 311 commands, 310 rows placed -> chains seed 3351330, 45 trades, 301 commands, 354 rows placed)
//   chains seed 3456059: 1817828500136052373 -> 9038807849693065880 (an earlier pick had moved it too) (chains seed 3456059, 59 trades, 292 commands, 289 rows placed -> chains seed 3456059, 43 trades, 310 commands, 298 rows placed)
//   chains seed 3560788: 5397962162622300398 -> 2170094277734349720 (an earlier pick had moved it too) (chains seed 3560788, 73 trades, 359 commands, 337 rows placed -> chains seed 3560788, 60 trades, 363 commands, 422 rows placed)
//   chains seed 3665517: 3084783482698433102 -> 11220893490402964604 (chains seed 3665517, 70 trades, 347 commands, 326 rows placed -> chains seed 3665517, 70 trades, 347 commands, 380 rows placed)
//   chains seed 3770246: 15996277680102595200 -> 1535576416135278226 (chains seed 3770246, 76 trades, 362 commands, 298 rows placed -> chains seed 3770246, 62 trades, 346 commands, 372 rows placed)
// Fill recalculation corrections move 6 of the 108 digests on the integrated tree (fill recalculation integration:
// the behaviour half of the lane's hash commit b65cee22, which says why each
// moves -- finding 4, bc5f7a21). Harvested with PINEFORGE_V19E_HARVEST; the
// lane's seventh, chains seed 1780395 (a digest-only move on its tree), does
// not move here, and every count is this tree's (the integrated source rules' picks had moved each
// of these seeds before):
//   reversals seed 314187: 2936193272230691901 -> 8480529943005853423 (168 trades, 628 commands, 582 rows placed -> 196 trades, 673 commands, 657 rows placed)
//   reversals seed 1780393: 15749505417408196912 -> 17449904882900142298
//   reversals seed 3246599: 7365380738509267810 -> 14507000991737484187 (147 trades, 455 commands, 507 rows placed -> 149 trades, 455 commands, 514 rows placed)
//   brackets seed 314188: 6185985077652624317 -> 15155965389917690170 (144 trades, 818 commands, 919 rows placed -> 134 trades, 837 commands, 932 rows placed)
//   brackets seed 1780394: 5435028051816123314 -> 12091946260420883994 (95 trades, 697 commands, 705 rows placed -> 96 trades, 721 commands, 761 rows placed)
//   chains seed 314189: 3920721464232107171 -> 14595591561869877759 (62 trades, 465 commands, 490 rows placed -> 75 trades, 498 commands, 527 rows placed)
// Integrated order and margin rules re-harvested it once on the integrated tree (main 962960b3 and the
// wave-J picks) with PINEFORGE_V19E_HARVEST; the same harvest against main
// reproduces every old value. 108 of 108 digests move, each marked with
// the pick(s) at whose boundary it moved (a harvest at every pick); an
// instrumented copy of the adapter (scratch only) shows the rule of each
// such pick firing in the run on the final tree; a pick marked superseded
// moved the run at its boundary, and its rule fires in the run at the
// boundary before the named later pick, not after it:
//   reversals seed 104729: 14377401231487041547 -> 12925325283399332139 (131 trades, 397 commands, 435 rows placed -> 131 trades, 397 commands, 438 rows placed) [W3B void exit; W4 F08]
//   reversals seed 209458: 8277084373591058696 -> 10024640008279748788 (123 trades, 379 commands, 419 rows placed -> 124 trades, 379 commands, 418 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 314187: 8480529943005853423 -> 2794849691207223034 (196 trades, 673 commands, 657 rows placed -> 235 trades, 723 commands, 742 rows placed) [W3B void exit; W8D; W8A R-B; W8A R3]
//   reversals seed 418916: 6549991687676950761 -> 16010591667054285812 (107 trades, 381 commands, 383 rows placed -> 107 trades, 372 commands, 373 rows placed) [W3B void exit]
//   reversals seed 523645: 9953188267307049090 -> 16125481158763653444 (104 trades, 417 commands, 379 rows placed -> 104 trades, 417 commands, 380 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 628374: 16185846816223020088 -> 4132505341042249934 (126 trades, 412 commands, 399 rows placed -> 124 trades, 404 commands, 394 rows placed) [W3B void exit; W5 C1]
//   reversals seed 733103: 4216355035770739779 -> 10949395400367693376 (138 trades, 387 commands, 413 rows placed -> 138 trades, 387 commands, 412 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 837832: 6363178433100572906 -> 2687164286151755975 (91 trades, 401 commands, 366 rows placed -> 90 trades, 401 commands, 369 rows placed) [W3B void exit]
//   reversals seed 942561: 1473820887994227184 -> 6131133790994226055 (98 trades, 408 commands, 366 rows placed -> 98 trades, 408 commands, 367 rows placed) [W3B void exit; W8A R3; R1-CONSOLIDATE R-A]
//   reversals seed 1047290: 9193554944507238062 -> 12699224912122031164 (133 trades, 395 commands, 392 rows placed -> 137 trades, 390 commands, 399 rows placed) [W3B void exit; W8E C1]
//   reversals seed 1152019: 6981925030785360377 -> 10462491692893518576 (151 trades, 397 commands, 421 rows placed -> 152 trades, 397 commands, 426 rows placed) [W3B void exit; W4 F08; W8A R-B; R1-CONSOLIDATE R1]
//   reversals seed 1256748: 5305403161869337627 -> 10671261055934450290 (118 trades, 402 commands, 374 rows placed -> 117 trades, 401 commands, 373 rows placed) [W3B void exit]
//   reversals seed 1361477: 9475766261620659540 -> 3043805792067546930 (106 trades, 411 commands, 389 rows placed -> 100 trades, 409 commands, 390 rows placed) [W3B void exit; W4 DORM]
//   reversals seed 1466206: 4927715982682604365 -> 11441719398179537978 (151 trades, 372 commands, 413 rows placed -> 156 trades, 387 commands, 440 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 1570935: 12202956723937736421 -> 18024148252823409663 (69 trades, 344 commands, 273 rows placed -> 69 trades, 344 commands, 269 rows placed) [W3B void exit; W8A R3]
//   reversals seed 1675664: 1308277235911883001 -> 10035800005689134556 (118 trades, 389 commands, 409 rows placed -> 111 trades, 379 commands, 394 rows placed) [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   reversals seed 1780393: 17449904882900142298 -> 3777516334616247576 (196 trades, 702 commands, 665 rows placed -> 192 trades, 691 commands, 650 rows placed) [W3B void exit; W8D; W8A R-B]
//   reversals seed 1885122: 16795999522017645296 -> 2275854726471319605 (127 trades, 396 commands, 391 rows placed -> 127 trades, 396 commands, 402 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B; R1-CONSOLIDATE R-A]
//   reversals seed 1989851: 6779215636140632786 -> 11265413284249527184 (173 trades, 429 commands, 449 rows placed -> 171 trades, 429 commands, 451 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   reversals seed 2094580: 15115396572137765888 -> 8444874965488324792 [W3B void exit]
//   reversals seed 2199309: 1053394249578594394 -> 5727820387840827666 (124 trades, 398 commands, 378 rows placed -> 122 trades, 400 commands, 378 rows placed) [W3B void exit; W4 F08; W8A R-B; R1-CONSOLIDATE R1]
//   reversals seed 2304038: 314047600622510661 -> 16340996993447103239 (149 trades, 412 commands, 440 rows placed -> 162 trades, 409 commands, 437 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 2408767: 3946903920860189031 -> 2756298568903753126 (138 trades, 418 commands, 417 rows placed -> 138 trades, 418 commands, 419 rows placed) [W3B void exit]
//   reversals seed 2513496: 8490080330531136220 -> 8654109025937810515 (103 trades, 392 commands, 393 rows placed -> 102 trades, 393 commands, 399 rows placed) [W3B void exit]
//   reversals seed 2618225: 12238138393722192163 -> 12615617675046204564 (105 trades, 411 commands, 399 rows placed -> 105 trades, 412 commands, 400 rows placed) [W3B void exit]
//   reversals seed 2722954: 2863182994793154059 -> 9207129964188117780 (152 trades, 394 commands, 448 rows placed -> 154 trades, 400 commands, 456 rows placed) [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   reversals seed 2827683: 13953002312094633174 -> 11406439758950114475 (48 trades, 347 commands, 229 rows placed -> 45 trades, 340 commands, 197 rows placed) [W3B void exit; W8A R3]
//   reversals seed 2932412: 12936186547753035500 -> 11829483237718104981 (96 trades, 360 commands, 330 rows placed -> 92 trades, 366 commands, 327 rows placed) [W3B void exit]
//   reversals seed 3037141: 11138119210196651599 -> 4678338477382770081 (118 trades, 408 commands, 398 rows placed -> 114 trades, 405 commands, 409 rows placed) [W3B void exit]
//   reversals seed 3141870: 11186738496014205060 -> 15598437293592346454 (116 trades, 402 commands, 404 rows placed -> 66 trades, 347 commands, 260 rows placed) [W3B void exit; W8A R3; R1-CONSOLIDATE R-A]
//   reversals seed 3246599: 14507000991737484187 -> 10688861328799387616 (149 trades, 455 commands, 514 rows placed -> 168 trades, 485 commands, 555 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   reversals seed 3351328: 8856317689282633932 -> 14703653017612176717 [W3B void exit]
//   reversals seed 3456057: 1680641833169632427 -> 12370377506510123879 (87 trades, 373 commands, 350 rows placed -> 87 trades, 373 commands, 351 rows placed) [W3B void exit; R1-CONSOLIDATE R-A]
//   reversals seed 3560786: 17785508903938760497 -> 4523288504224647910 (147 trades, 397 commands, 435 rows placed -> 153 trades, 403 commands, 452 rows placed) [W3B void exit; W8A R-B; R1-CONSOLIDATE R-A]
//   reversals seed 3665515: 17135221856069256209 -> 14246593818834397991 (132 trades, 392 commands, 402 rows placed -> 136 trades, 393 commands, 424 rows placed) [W3B void exit; W8A R-B]
//   reversals seed 3770244: 16348052548195448490 -> 920766308841330226 (53 trades, 339 commands, 267 rows placed -> 34 trades, 321 commands, 223 rows placed) [W3B void exit; W5 C1; W8A R3]
//   brackets seed 104730: 14413849309182271769 -> 7562978076140294353 (82 trades, 521 commands, 568 rows placed -> 84 trades, 472 commands, 586 rows placed) [W3B void exit; W4 F08]
//   brackets seed 209459: 17836979205695001440 -> 918119817585072101 (76 trades, 487 commands, 569 rows placed -> 79 trades, 588 commands, 642 rows placed) [W3 F05 rule A; W3B void exit; W8E C1]
//   brackets seed 314188: 15155965389917690170 -> 9866841135197940589 (134 trades, 837 commands, 932 rows placed -> 120 trades, 788 commands, 950 rows placed) [W3 F05 rule A; W3B void exit; W4 F19c]
//   brackets seed 418917: 3737662390130165609 -> 345551147133871958 (94 trades, 557 commands, 632 rows placed -> 94 trades, 524 commands, 629 rows placed) [W3B void exit]
//   brackets seed 523646: 10672250305191215856 -> 3598556121825612327 (71 trades, 517 commands, 451 rows placed -> 73 trades, 524 commands, 523 rows placed) [W3B void exit]
//   brackets seed 628375: 1855891803821441106 -> 10787524866046025632 (101 trades, 524 commands, 724 rows placed -> 92 trades, 580 commands, 741 rows placed) [TVDEF-DROPS R3; W3 F05 rule A; W3B void exit; W4 F08]
//   brackets seed 733104: 12279391351944236297 -> 12647837381492911624 (91 trades, 520 commands, 628 rows placed -> 105 trades, 546 commands, 689 rows placed) [W3 F05 rule A; W3B void exit; W8E C1]
//   brackets seed 837833: 5785846610847751202 -> 9142292326310325449 (88 trades, 482 commands, 547 rows placed -> 60 trades, 471 commands, 504 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   brackets seed 942562: 7040999793872498538 -> 1575526034554365613 (85 trades, 490 commands, 457 rows placed -> 96 trades, 541 commands, 581 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   brackets seed 1047291: 14314528608775687405 -> 3479520250185906772 (85 trades, 468 commands, 547 rows placed -> 84 trades, 508 commands, 578 rows placed) [W3 F05 rule A; W3B void exit]
//   brackets seed 1152020: 13142231282207717561 -> 14362220529398004157 (76 trades, 478 commands, 687 rows placed -> 71 trades, 559 commands, 681 rows placed) [W3B void exit; W4 F08]
//   brackets seed 1256749: 15849491031983505500 -> 18185683915043225509 (88 trades, 511 commands, 566 rows placed -> 85 trades, 510 commands, 578 rows placed) [W3B void exit]
//   brackets seed 1361478: 9918882490509451201 -> 12383757188086100027 (81 trades, 540 commands, 556 rows placed -> 87 trades, 538 commands, 598 rows placed) [W3B void exit]
//   brackets seed 1466207: 16303049545172805242 -> 13395291126983886538 (70 trades, 568 commands, 669 rows placed -> 86 trades, 571 commands, 692 rows placed) [W3B void exit]
//   brackets seed 1570936: 8808473759868459315 -> 17661091441404936538 (69 trades, 475 commands, 647 rows placed -> 66 trades, 475 commands, 665 rows placed) [W3B void exit]
//   brackets seed 1675665: 15751662755974333447 -> 12371414418607433001 (87 trades, 520 commands, 602 rows placed -> 74 trades, 501 commands, 551 rows placed) [TVDEF-DROPS R3, superseded by W3B void exit; W3B void exit; W4 F08]
//   brackets seed 1780394: 12091946260420883994 -> 7524564435896309120 (96 trades, 721 commands, 761 rows placed -> 93 trades, 692 commands, 780 rows placed) [W3 F05 rule A; W3B void exit; W4 F19c]
//   brackets seed 1885123: 355520822114888679 -> 17554269931279056335 (89 trades, 542 commands, 583 rows placed -> 93 trades, 540 commands, 738 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8E C1]
//   brackets seed 1989852: 5402310364412118994 -> 14174662451420240772 (89 trades, 505 commands, 639 rows placed -> 77 trades, 558 commands, 683 rows placed) [W3 F05 rule A; W3B void exit; W4 F19a]
//   brackets seed 2094581: 11372035822747614056 -> 4473743503459375456 (85 trades, 496 commands, 575 rows placed -> 73 trades, 520 commands, 601 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   brackets seed 2199310: 14176875954190827756 -> 5399518682810858268 (79 trades, 446 commands, 504 rows placed -> 76 trades, 452 commands, 575 rows placed) [TVDEF-DROPS R3, superseded by W3B void exit; W3B void exit; W4 F08]
//   brackets seed 2304039: 15236878832940726852 -> 12383750543640558931 (94 trades, 577 commands, 623 rows placed -> 89 trades, 548 commands, 663 rows placed) [W3B void exit]
//   brackets seed 2408768: 4629113575017480307 -> 5478903712594868650 (78 trades, 528 commands, 676 rows placed -> 71 trades, 527 commands, 614 rows placed) [W3B void exit]
//   brackets seed 2513497: 1774065971302770478 -> 5629628733882308382 (86 trades, 524 commands, 508 rows placed -> 72 trades, 507 commands, 525 rows placed) [W3B void exit]
//   brackets seed 2618226: 14075994758817023751 -> 14281581543217611485 (77 trades, 512 commands, 581 rows placed -> 73 trades, 508 commands, 558 rows placed) [W3B void exit]
//   brackets seed 2722955: 4051940090401488259 -> 6533341922887312293 (97 trades, 510 commands, 704 rows placed -> 93 trades, 490 commands, 657 rows placed) [W3 F05 rule A; W3B void exit; W4 F08]
//   brackets seed 2827684: 11315777065199433571 -> 11549075198333019681 (93 trades, 530 commands, 631 rows placed -> 66 trades, 557 commands, 594 rows placed) [W3B void exit]
//   brackets seed 2932413: 4716911134077760843 -> 15594624435547718078 (75 trades, 469 commands, 515 rows placed -> 73 trades, 509 commands, 552 rows placed) [W3B void exit]
//   brackets seed 3037142: 9921951745340606853 -> 8625746513086268806 (72 trades, 476 commands, 521 rows placed -> 64 trades, 507 commands, 528 rows placed) [W3B void exit]
//   brackets seed 3141871: 5531345307764558073 -> 9112443912224141062 (101 trades, 537 commands, 665 rows placed -> 95 trades, 558 commands, 645 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   brackets seed 3246600: 13285723008256739950 -> 15164668017906893228 (115 trades, 657 commands, 863 rows placed -> 124 trades, 633 commands, 797 rows placed) [W3 F05 rule A; W3B void exit; W4 F08]
//   brackets seed 3351329: 14331750725646803575 -> 8445431132239256351 (85 trades, 504 commands, 520 rows placed -> 86 trades, 543 commands, 615 rows placed) [W3B void exit]
//   brackets seed 3456058: 7444517548780988427 -> 17096340679869233820 (80 trades, 530 commands, 529 rows placed -> 73 trades, 530 commands, 558 rows placed) [W3B void exit]
//   brackets seed 3560787: 5589169095865416088 -> 5173892073438342031 (101 trades, 500 commands, 583 rows placed -> 96 trades, 506 commands, 588 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   brackets seed 3665516: 3100862192505875197 -> 13707670575754008369 (92 trades, 571 commands, 626 rows placed -> 75 trades, 559 commands, 694 rows placed) [W3B void exit]
//   brackets seed 3770245: 5122510577651000745 -> 11684879077355395000 (78 trades, 503 commands, 560 rows placed -> 79 trades, 510 commands, 573 rows placed) [W3B void exit; W4 F08]
//   chains seed 104731: 11442749230602752319 -> 4961901654803425155 (67 trades, 318 commands, 355 rows placed -> 67 trades, 318 commands, 348 rows placed) [W3B void exit; W4 F08]
//   chains seed 209460: 973054536545442904 -> 11415452759840164455 (66 trades, 384 commands, 419 rows placed -> 71 trades, 379 commands, 424 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B]
//   chains seed 314189: 14595591561869877759 -> 800157839082870006 (75 trades, 498 commands, 527 rows placed -> 83 trades, 491 commands, 516 rows placed) [W3 F05 rule A; W3B void exit; W8D, superseded by W8A R-B; W4 F19c; W8A R-B]
//   chains seed 418918: 13576086977686921552 -> 4820568811517812619 [W3B void exit]
//   chains seed 523647: 13312605232919440966 -> 146053814318818740 [W3B void exit]
//   chains seed 628376: 6547333340447752844 -> 17614793864897068161 (73 trades, 342 commands, 367 rows placed -> 73 trades, 342 commands, 350 rows placed) [W3B void exit; W4 F08]
//   chains seed 733105: 3389962382455065848 -> 4167100239005267285 (65 trades, 369 commands, 421 rows placed -> 67 trades, 369 commands, 415 rows placed) [W3B void exit; W8A R-B]
//   chains seed 837834: 10071629273929733187 -> 1658255311856021412 [W3B void exit]
//   chains seed 942563: 15248982654499518174 -> 6339945337346473638 [W3B void exit]
//   chains seed 1047292: 6473049927299403237 -> 730910484327473289 (34 trades, 363 commands, 400 rows placed -> 35 trades, 363 commands, 402 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   chains seed 1152021: 5657155561465537738 -> 7776152202237345240 (64 trades, 338 commands, 409 rows placed -> 72 trades, 351 commands, 401 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W4 F08; W8A R-B]
//   chains seed 1256750: 140926706188109974 -> 15009504967454947641 [W3B void exit]
//   chains seed 1361479: 1884320088982623449 -> 14955372577578561066 [W3B void exit]
//   chains seed 1466208: 17488515754754645248 -> 13676647888332124949 (78 trades, 390 commands, 407 rows placed -> 79 trades, 388 commands, 405 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B]
//   chains seed 1570937: 8944738996467660919 -> 202435186057658374 (68 trades, 353 commands, 354 rows placed -> 76 trades, 358 commands, 358 rows placed) [W3B void exit; W8A R-B; W8A R3]
//   chains seed 1675666: 3579325126147100396 -> 3770602179437410615 (64 trades, 314 commands, 355 rows placed -> 64 trades, 314 commands, 346 rows placed) [W3B void exit; W4 F08]
//   chains seed 1780395: 17646633536556052253 -> 14674860695032071620 (67 trades, 438 commands, 465 rows placed -> 67 trades, 440 commands, 482 rows placed) [W3B void exit; W8D]
//   chains seed 1885124: 7799970005878023626 -> 6942996273005923496 (62 trades, 362 commands, 378 rows placed -> 60 trades, 362 commands, 336 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R3]
//   chains seed 1989853: 3042300852731654308 -> 7007249540920133426 (75 trades, 350 commands, 372 rows placed -> 76 trades, 351 commands, 381 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B]
//   chains seed 2094582: 9104693962049720988 -> 9887369544729338515 [W3B void exit]
//   chains seed 2199311: 3043920897357867824 -> 4082722409939848804 (56 trades, 321 commands, 327 rows placed -> 56 trades, 321 commands, 328 rows placed) [W3B void exit; W4 F08; W8A R3]
//   chains seed 2304040: 17550770482504522165 -> 8018172237702962449 (61 trades, 330 commands, 349 rows placed -> 64 trades, 326 commands, 339 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit]
//   chains seed 2408769: 10315907993814478663 -> 10601587719066905856 (62 trades, 349 commands, 378 rows placed -> 63 trades, 349 commands, 377 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B]
//   chains seed 2513498: 11887874226824834835 -> 10758446752353699061 (50 trades, 344 commands, 365 rows placed -> 50 trades, 344 commands, 354 rows placed) [W3B void exit; W8A R3]
//   chains seed 2618227: 8569167112979511745 -> 5354971660748769171 [W3B void exit]
//   chains seed 2722956: 1052992062651979911 -> 2693529084803416692 (59 trades, 355 commands, 422 rows placed -> 59 trades, 355 commands, 391 rows placed) [W3B void exit; W4 F08; W8A R-B]
//   chains seed 2827685: 18246893670312018403 -> 8753155635371523673 (54 trades, 342 commands, 370 rows placed -> 74 trades, 341 commands, 400 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8E C1; W8A R-B]
//   chains seed 2932414: 16270472390219306311 -> 18215172146061067714 [W3B void exit]
//   chains seed 3037143: 14669408219364885155 -> 1905765453874616921 [W3B void exit]
//   chains seed 3141872: 4441359501225912121 -> 15456267325861807530 (59 trades, 364 commands, 395 rows placed -> 64 trades, 366 commands, 416 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W8A R-B]
//   chains seed 3246601: 4493812043353694436 -> 4424154706609241721 (73 trades, 444 commands, 515 rows placed -> 96 trades, 464 commands, 500 rows placed) [W3 F05 rule A, superseded by W3B void exit; W3B void exit; W4 F08; W4 F19c; W8A R-B]
//   chains seed 3351330: 10753585802392999956 -> 16665891776065465266 [W3B void exit]
//   chains seed 3456059: 9038807849693065880 -> 8183628840974573929 (43 trades, 310 commands, 298 rows placed -> 43 trades, 310 commands, 268 rows placed) [W3B void exit; W8A R3]
//   chains seed 3560788: 2170094277734349720 -> 3614987093622666609 (60 trades, 363 commands, 422 rows placed -> 61 trades, 363 commands, 426 rows placed) [W3B void exit; W8A R-B]
//   chains seed 3665517: 11220893490402964604 -> 11464826053545175105 (70 trades, 347 commands, 380 rows placed -> 72 trades, 347 commands, 376 rows placed) [W3B void exit; W8A R-B]
//   chains seed 3770246: 1535576416135278226 -> 6257524543885771248 (62 trades, 346 commands, 372 rows placed -> 63 trades, 346 commands, 364 rows placed) [W3B void exit; W5 C1; W4 F08]
// Admission and margin corrections re-harvested it once on the integrated tree (integrated order and margin rules 4efcb8c5 and
// Admission and margin corrections' ten commits) with PINEFORGE_V19E_HARVEST; the same harvest against
// Integrated order and margin rules reproduces every old row. 4 of 108 digests move, each marked with the
// commit(s) at whose boundary it moved (a harvest at every commit): only the
// picked W5B-ENG-MARGIN-RESIDUAL rules SB and PC move any; CA, PA, SZ, FU,
// MS, SS, OU and OF move none. The rules are TradingView's (their lanes'
// tests/fixtures tapes):
//   reversals seed 418916: 16010591667054285812 -> 8603512707567609453 (107 trades, 372 commands, 373 rows placed -> 106 trades, 372 commands, 373 rows placed) [W5B SB]
//   reversals seed 1675664: 10035800005689134556 -> 9885010638859166194 (111 trades, 379 commands, 394 rows placed -> 110 trades, 379 commands, 394 rows placed) [W5B SB]
//   reversals seed 2199309: 5727820387840827666 -> 3773617840179934238 (122 trades, 400 commands, 378 rows placed -> 122 trades, 400 commands, 380 rows placed) [W5B PC]
//   reversals seed 3351328: 14703653017612176717 -> 6358143307834022586 (108 trades, 414 commands, 363 rows placed -> 106 trades, 414 commands, 363 rows placed) [W5B SB]
// Fill recalculation corrections re-harvested it the same way on its tree (8988faff and the
// lane's ten rule commits); the same harvest against 8988faff reproduces every
// old value. 6 of 108 digests move, and a harvest after each rule commit places
// each move at the commits named in brackets: M1 (a close the recalculation of
// a fill inside a leg places fills at the end of that leg, `immediately` or
// not, tests/fixtures/coof_immediate_close), M1e (every exit one path point
// triggers fills there before that point recalculates,
// tests/fixtures/coof_same_point_exits) and FP17 (an exit limit the
// recalculation of an entry's open fill places at or through the open print
// fills there, tests/fixtures/coof_open_limit):
//   reversals seed 314187: 2794849691207223034 -> 6746884236832554282 (235 trades, 723 commands, 742 rows placed -> 235 trades, 723 commands, 742 rows placed) [TAIL-D FP17]
//   brackets seed 314188: 9866841135197940589 -> 12119427392368104304 (120 trades, 788 commands, 950 rows placed -> 120 trades, 788 commands, 950 rows placed) [TAIL-D FP17]
//   brackets seed 1780394: 7524564435896309120 -> 6621438182284286369 (93 trades, 692 commands, 780 rows placed -> 92 trades, 671 commands, 752 rows placed) [TAIL-D M1e, FP17]
//   brackets seed 3246600: 15164668017906893228 -> 15943260418411472413 (124 trades, 633 commands, 797 rows placed -> 98 trades, 629 commands, 829 rows placed) [TAIL-D M1e]
//   chains seed 314189: 800157839082870006 -> 16211312595913436604 (83 trades, 491 commands, 516 rows placed -> 83 trades, 491 commands, 518 rows placed) [TAIL-D M1, FP17]
//   chains seed 3246601: 4424154706609241721 -> 13884755031629811470 (96 trades, 464 commands, 500 rows placed -> 96 trades, 464 commands, 498 rows placed) [TAIL-D M1]
// Lane TAIL-H re-harvested it once on its tree (engine 9e6196ca and the
// lane's commits) with PINEFORGE_V19E_HARVEST: the harvest on the lane's rule-PS commit
// reproduces every old value and the one on its rule-PK commit every new
// one, so each move is rule PK's (a margin call hands the position it leaves
// to the exits in their queue order again, tests/fixtures/exit_reservation);
// no count moves:
//   reversals seed 314187: 2794849691207223034 -> 14528917797583302432 (235 trades, 723 commands, 742 rows placed) [TAIL-H PK]
//   reversals seed 3141870: 15598437293592346454 -> 9350461461386796741 (66 trades, 347 commands, 260 rows placed) [TAIL-H PK]
//   reversals seed 3770244: 920766308841330226 -> 10085504415528449775 (34 trades, 321 commands, 223 rows placed) [TAIL-H PK]
//   chains seed 1570937: 202435186057658374 -> 7515518570456744171 (76 trades, 358 commands, 358 rows placed) [TAIL-H PK]
//   chains seed 1885124: 6942996273005923496 -> 15441784586956253521 (60 trades, 362 commands, 336 rows placed) [TAIL-H PK]
//   chains seed 2199311: 4082722409939848804 -> 2275122436928983111 (56 trades, 321 commands, 328 rows placed) [TAIL-H PK]
//   chains seed 3456059: 8183628840974573929 -> 17080496727403308679 (43 trades, 310 commands, 268 rows placed) [TAIL-H PK]
// Fill and close-pass corrections re-harvested it once on its tree (the exit correction's
// rule applied to order and timing integration 8988faff, then the six fill and close rules) with
// PINEFORGE_V19E_HARVEST; the same harvest against 8988faff reproduces every
// old row. 13 of 108 digests move, each marked with the commit(s) at whose
// boundary it moved (a harvest at every commit; W8E's rule A and TAIL-C's
// magnifier, admission and infinite-quantity rules move none; W2 = the refill
// after a fill forced onto a leg's end, OPEN = the exit stop born through by a
// later open fill, POOC = the close pass's priced adds):
//   reversals seed 104729: 12925325283399332139 -> 1790576907302357908 (131 trades, 397 commands, 438 rows placed -> 124 trades, 397 commands, 444 rows placed) [TAIL-C POOC]
//   reversals seed 314187: 2794849691207223034 -> 6369004299673343988 (235 trades, 723 commands, 742 rows placed -> 220 trades, 713 commands, 709 rows placed) [TAIL-C W2; TAIL-C OPEN]
//   reversals seed 628374: 4132505341042249934 -> 11954619287366675874 (124 trades, 404 commands, 394 rows placed -> 132 trades, 411 commands, 403 rows placed) [TAIL-C POOC]
//   reversals seed 1152019: 10462491692893518576 -> 10245107961889113516 (152 trades, 397 commands, 426 rows placed -> 141 trades, 392 commands, 444 rows placed) [TAIL-C POOC]
//   reversals seed 1675664: 9885010638859166194 -> 13300180944349916279 (110 trades, 379 commands, 394 rows placed -> 120 trades, 404 commands, 439 rows placed) [TAIL-C POOC]
//   reversals seed 1780393: 3777516334616247576 -> 145486145448837641 (192 trades, 691 commands, 650 rows placed -> 178 trades, 660 commands, 613 rows placed) [TAIL-C W2; TAIL-C OPEN]
//   reversals seed 2199309: 3773617840179934238 -> 15378875764722406544 (122 trades, 400 commands, 380 rows placed -> 123 trades, 401 commands, 391 rows placed) [TAIL-C POOC]
//   reversals seed 2722954: 9207129964188117780 -> 13574645891582671747 (154 trades, 400 commands, 456 rows placed -> 139 trades, 398 commands, 445 rows placed) [TAIL-C POOC]
//   reversals seed 3246599: 10688861328799387616 -> 2179811162140710357 (168 trades, 485 commands, 555 rows placed -> 156 trades, 467 commands, 537 rows placed) [TAIL-C POOC]
//   reversals seed 3770244: 920766308841330226 -> 15875985722928681968 (34 trades, 321 commands, 223 rows placed -> 34 trades, 321 commands, 226 rows placed) [TAIL-C POOC]
//   brackets seed 1780394: 7524564435896309120 -> 14543837208249092685 (93 trades, 692 commands, 780 rows placed -> 93 trades, 692 commands, 781 rows placed) [TAIL-C OPEN]
//   chains seed 314189: 800157839082870006 -> 1760223447026107653 (83 trades, 491 commands, 516 rows placed -> 81 trades, 487 commands, 505 rows placed) [TAIL-C W2]
//   chains seed 1780395: 14674860695032071620 -> 17472316981750834312 (67 trades, 440 commands, 482 rows placed -> 63 trades, 430 commands, 475 rows placed) [TAIL-C W2]
// Immediate-close recalculation correction re-harvested it once on its tree with PINEFORGE_V19E_HARVEST.
// 3 of 108 digests move, all at its commit "an immediate close the bar's
// calculation executes is final for the bar" (the table held at the lane's
// time() commit 1b67b6c6: its debug ctest ran this row green). Each is a
// calc_on_order_fills configuration without process_orders_on_close that
// closes immediately (strategy.close(immediately = true)): TradingView runs no
// fill recalculation after such a close and fills an entry sent behind it at
// the next bar's open (tests/fixtures/coof_immediate_close):
//   reversals seed 1780393: 3777516334616247576 -> 1465470659302029377 (192 trades, 691 commands, 650 rows placed -> 191 trades, 700 commands, 665 rows placed)
//   chains seed 314189: 800157839082870006 -> 15999827188627897905 (83 trades, 491 commands, 516 rows placed -> 94 trades, 526 commands, 543 rows placed)
//   chains seed 1780395: 14674860695032071620 -> 1417054795560865178 (67 trades, 440 commands, 482 rows placed -> 73 trades, 456 commands, 505 rows placed)
// Combined fill and margin integration harvested it once more on the integrated tree (engine main 7239ab37
// with lanes TAIL-A, TAIL-B, TAIL-G, TAIL-D, TAIL-H, TAIL-E and TAIL-C picked,
// in that order) and at each lane boundary of that history. main reproduces
// every old value; TAIL-A, TAIL-B, TAIL-G, TAIL-H's rule PS, TAIL-E's time()
// rule and TAIL-C's infinite-quantity rule move none; 6 digests move at
// TAIL-D's picks, 7 at TAIL-H's rule PK, 13 at TAIL-C's picks and 4 at
// TAIL-E's immediate-close pick. A digest moved at one lane's picks alone
// equals that lane's value above, but for reversals seed 2199309, which
// TAIL-C's picks move to its counts and to another transcript than on its
// own tree. The runs below move at several lanes' picks; with those rules in
// one run each is no single lane's value (main -> the integrated tree):
//   reversals seed 314187: 2794849691207223034 -> 15896989768062521734 (235 trades, 723 commands, 742 rows placed -> 220 trades, 710 commands, 708 rows placed) [TAIL-D then TAIL-H PK then TAIL-C then TAIL-E M5]
//   reversals seed 1780393: 3777516334616247576 -> 7352429137180502973 (192 trades, 691 commands, 650 rows placed -> 177 trades, 669 commands, 628 rows placed) [TAIL-C then TAIL-E M5]
//   reversals seed 2199309: 3773617840179934238 -> 7434878463000589134 (122 trades, 400 commands, 380 rows placed -> 123 trades, 401 commands, 391 rows placed) [TAIL-C]
//   reversals seed 3770244: 920766308841330226 -> 5669930245333977489 (34 trades, 321 commands, 223 rows placed -> 34 trades, 321 commands, 226 rows placed) [TAIL-H PK then TAIL-C]
//   brackets seed 1780394: 7524564435896309120 -> 7591142039497383648 (93 trades, 692 commands, 780 rows placed -> 92 trades, 671 commands, 752 rows placed) [TAIL-D then TAIL-C]
//   chains seed 314189: 800157839082870006 -> 4910930847136591687 (83 trades, 491 commands, 516 rows placed -> 79 trades, 477 commands, 480 rows placed) [TAIL-D then TAIL-C then TAIL-E M5]
//   chains seed 1780395: 14674860695032071620 -> 1070411562087501788 (67 trades, 440 commands, 482 rows placed -> 57 trades, 436 commands, 463 rows placed) [TAIL-C then TAIL-E M5]
//
// The resting-limit tick reach re-harvested 9 values the same way, on its tree: a
// calc_on_order_fills limit exit that closes the position held when it is placed, on
// the chart path and not yet reached where it is placed, rests at its tick-built
// threshold (RestingLimitTickReach, src/compat/pine/callback_lifecycle_rules.hpp).
// Every moved configuration runs calc_on_order_fills, and a working request's trigger
// price is part of the transcript; every closed trade is the same in every field, as
// are the trades, commands and rows placed in each label (the same harvest against
// main 44eab7b1 reproduces every old value):
//   reversals seed 314187: 15896989768062521734 -> 18108469526809334996
//   reversals seed 1780393: 7352429137180502973 -> 2813325518340450122
//   reversals seed 3246599: 2179811162140710357 -> 18025952178484281790
//   brackets seed 314188: 12119427392368104304 -> 5626204446991468979
//   brackets seed 1780394: 7591142039497383648 -> 5509523710559050159
//   brackets seed 3246600: 15943260418411472413 -> 1519353229550935462
//   chains seed 314189: 4910930847136591687 -> 18266502754563434276
//   chains seed 1780395: 1070411562087501788 -> 4910402023661469991
//   chains seed 3246601: 13884755031629811470 -> 13715974753572872612
//
// Dropping the calc_on_order_fills competing chart-tick shift re-harvested 2 values the
// same way, on its tree: a stop or limit leg of a strategy.exit staged in a fill
// recalculation beside another key of the book keeps the trigger exit() installed
// instead of one moved half a tick outward (TradingView has no such exclusion:
// tests/fixtures/coof_competing_tick). Both configurations run calc_on_order_fills, and
// a working request's trigger price is part of the transcript: the only folded values
// that move are 10 (brackets, legs X_B) and 34 (chains, legs rel) trigger prices of exit
// request definitions, and the per-bar digests they feed. Every fill, every other fact
// of every command event, every pending order row, the position, the equity and every
// closed trade are the same in every field, as are the trades, commands and rows placed
// in each label (the same harvest against main 7a1f01c0 reproduces every old value):
//   brackets seed 314188: 5626204446991468979 -> 13444318351679181243
//   chains seed 314189: 18266502754563434276 -> 300926759266208037
// expectation corrected (1 of 108 configurations), because PineExecutionAdapter::close("") and close_all() now
// store the pending entry's real source id as its replacement key (they stored the empty string of a moved-from
// SourceId). When the full close fills, the entry transferred behind it is released with that key: before, it was
// released under key 0, so it was never registered under its id and a later same-id command could not see it
// (submit_or_replace, pine_adapter.cpp 4939 and 5300-5306); now it is. This configuration calls close_all() after
// its entries and never re-issues an id behind it, so the same-callback re-issue lookup of place_entry cannot fire
// here: the key at release is the only effect. The transcript folds events, pending-order rows, working requests,
// position, equity and counts, no hash. The measured difference of reversals seed 837832 is one closed trade fewer
// (90 -> 89) with commands (401) and rows placed (369) unchanged; which trade it is has not been identified. Harvested
// by the generator (tree = the 1.7.0 picks head 57e662382d, lab build); the same
// configuration still passes with the old value when the two captures are reverted (control run,
// on the pre-picks tree):
//   reversals seed 837832: 11651815776502670583 -> 7945713857493298121
// Pins the behaviour of the reversal-bookkeeping fix (credited-cohort skip in
// the purge, no closed-trade debit on a flip), harvested on a CLOUD build.
// A reversal on an id with opposite-side history preserves its newly credited
// opening: the purge skips the credited cohort, and the closed-trade debit
// is skipped on a position flip. Entries are no longer admitted past the
// pyramiding cap; closed-row counts differ. The same-glue OLD harvest
// reproduced the committed pins.
// Re-harvested with PINEFORGE_V19E_HARVEST: 25 of 108 rows change,
// all flagged reversal_on_reused_id; every other row is retained byte for byte.
// Re-harvested with PINEFORGE_V19E_HARVEST after the exit consumption, reservation and opening rules (what a filled
// opening spends, what a working exit reserves, what an exit id that has filled on an opening may fill again, and the
// order each opening of an entry id gets): 53 of 108 rows change, the 36 brackets rows and 17 reversals rows (indices
// 0, 1, 5, 6, 9, 10, 11, 13, 15, 17, 18, 20, 21, 22, 25, 33 and 34); the 36 chains rows and every other row are
// retained byte for byte. This table is the engine's own transcript, not a TradingView measurement; the rules it
// follows are pinned by test_exit_reservation_rule.
// Re-harvested with PINEFORGE_V19E_HARVEST after a still-working exit stopped placing an order at the openings that fill
// after it (the rule of the released v1.12.0 tree; the captured cases, answers digest d7520d72 and the same-bar cover, are
// kept): 22 of 108 rows change against the table above, the reversals rows 0, 1, 5, 6, 9, 10, 13, 15, 17, 18, 20, 21, 22,
// 25, 33 and 34 and the brackets rows 37, 42, 45, 58, 65 and 70. Fourteen of them (the reversals rows 0, 1, 5, 6, 9, 10,
// 13, 15, 18, 21, 22, 25, 33 and 34) return to the digest of v1.12.0; the other eight take digests that tree never had.
// 39 of 108 rows differ from v1.12.0 now: the 36 brackets rows and the reversals rows 11, 17 and 20; every other row is
// retained byte for byte. This table is the engine's own transcript, not a TradingView measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST after the same-bar cover was kept where the exit orders close the position anyway:
// one row changes against the table above, the brackets row 65, and only its digest (its trades, commands and rows placed are
// the same: its events differ). It takes a digest the released v1.12.0 tree never had; 39 of 108 rows still differ from
// v1.12.0, as above, and every other row is retained byte for byte. This table is the engine's own transcript, not a
// TradingView measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST after each quantity exit order of a same-id market add, called again in the
// same calculation, fills as its own trade row at a stop the add's bar crosses: one row changes against the table
// above, the brackets row 65, and only its digest (its trades, commands and rows placed are the same: its events
// differ). Every other row is retained byte for byte. This table is the engine's own transcript, not a TradingView
// measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST on a cloud build of 077d8158 after the commits since the last harvest
// (3216b32c changes trades; 1d50de6e changes events; the red-first test_reversal_purge_working_only fails before
// 1d50de6e and passes with it); which commit moves which row was NOT COMPARED: 57 rows change against the table above
// (reversals 34 of 36, brackets 23 of 36, chains 0 of 36), and only their digests (their trades, commands and rows
// placed are the same: their events differ). Every other row is retained byte for byte. This table is the engine's
// own transcript, not a TradingView measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST on a cloud build of 1ba01da1 after the commits since the last harvest on
// 077d8158 (4147fcf8 and 7d0cfc5b, long weekly feeds; b9a92108 and 1ba01da1, the exits of a reversal); which commit
// moves which row was NOT COMPARED: 3 rows change against the table above (brackets seeds 1466207, 2932413 and
// 3456058), and only their digests (their trades, commands and rows placed are the same: their events differ). Every
// other row is retained byte for byte. This table is the engine's own transcript, not a TradingView measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST on a cloud build of 5bf6affa after the commits since the last harvest: 37 rows
// change against the table above (brackets 16, chains 15, reversals 6), all with pyramiding 2. f50f7844, which measures each
// entry's named tick bracket from its own fill, changes six chains rows on its own (seeds 733105, 1570937, 1989853, 2408769,
// 2827685 and 3665517); its parent passes the table above. 017a6233, which keeps the entry records in a run that declares no
// quantity step, changes 35 rows, 34 of them in their trades: in all 34 the tree without it books the same trades when the run
// declares a step of 1e-8 (quantities compared to 1e-4, the two other rules that a step switches on held off). 391bb8e9 changes
// reversals seed 3665515, and only its digest. Every other row is retained byte for byte. This table is the engine's own
// transcript, not a TradingView measurement.
// Re-harvested with PINEFORGE_V19E_HARVEST on a cloud build of d4c61520, which measures the named tick brackets of a FIFO
// pyramid from each entry's fill also with process_orders_on_close and with calc_on_order_fills: 2 rows change against the
// table above. They are the only chains configurations with pyramiding 2, no magnifier and exactly one of the two settings:
// seed 1152021 (process_orders_on_close, trades 72 -> 69) and seed 314189 (calc_on_order_fills, trades 78 -> 95). The tree
// before that commit passes the table above. Every other row is retained byte for byte. This table is the engine's own
// transcript, not a TradingView measurement.
// expectation corrected (T4's merged adapter members, kTranscriptDigests, 21 of 108 values), because the merged adapter members changed the measured reversal and bracket transcripts: the trades of reversals seed 314187 move with #1196 (the OCA cancel tag in the group key); those of reversals seeds 104729, 418916, 523645, 837832, 1256748, 1361477, 1675664, 1885122, 2094580, 2199309, 2618225, 2932412, 3037141 and 3351328 and brackets seeds 1047291, 1256749 and 1780394 move with #1128 (an exit withdrawn at a full close); the other moved digests are hash folds.
//   8742168866778658880ull -> 15940146080492946418ull
//   14009527213747133101ull -> 14091190204876426274ull
//   14525987028154133345ull -> 17435227311552543453ull
//   13650932494160771170ull -> 14062873822806493266ull
//   16523966317735459432ull -> 961657677939539978ull
//   3991801720443383532ull -> 15121907011295427851ull
//   16885003224194948223ull -> 8205138324344866366ull
//   6591784592102870038ull -> 10035345967738879916ull
//   6832776961458888342ull -> 16789805862382256414ull
//   17049114443012476413ull -> 7858953636307963588ull
//   1211199957711746674ull -> 9727890792210612443ull
//   1780729747438737047ull -> 1500752161911213197ull
//   2679368786310258615ull -> 3115728790113585356ull
//   9403258093135058314ull -> 3671302620296151212ull
//   4561210242925110841ull -> 14795760180158099621ull
//   6035513511839422501ull -> 2396500559440632004ull
//   13075754683373545439ull -> 12029979131428919283ull
//   3655870063686360648ull -> 7949106387777804106ull
//   1191439054364122395ull -> 13702163716483464089ull
//   15551067836609675723ull -> 17959885725592752970ull
//   3831518412970230480ull -> 8310990465588497821ull
//
// #1055 (expectation corrected, TradingView reading) re-pinned three reversal
// configurations by the same harvest: at pyramiding 1, two other-side market
// entries placed with a close in one pass fill one lot, and a position closed
// behind them exits through the first entry.
//   reversals seed 523645: 14062873822806493266ull -> 14039441771294993667ull
//   reversals seed 1256748: 15121907011295427851ull -> 17237384713796637727ull
//   reversals seed 2513496: 3331954686561752916ull -> 1478492501554072033ull
// expectation corrected (#1265 level fill, kTranscriptDigests, 34 of 108 values), because an entry stop or limit that a later bar-magnifier sample of the bar crosses now fills at its level, not at that sample's price (measured on TradingView with owned scripts, 2026-12-05); 19 of them also change their trades, commands or rows placed (in parentheses); harvested in this test's own PINEFORGE_V19E_HARVEST mode on 9775b931:
//   reversals seed 209458: 6673515823183289519ull -> 9591748745479354768ull
//   reversals seed 418916: 17435227311552543453ull -> 18227804134068960668ull
//   reversals seed 628374: 8867894807448120702ull -> 16406548483396985596ull (130 trades, 405 commands, 405 rows placed -> 133 trades, 411 commands, 404 rows placed)
//   reversals seed 837832: 961657677939539978ull -> 9502117750668351073ull
//   reversals seed 1047290: 6201856738623516788ull -> 3581026100185056652ull
//   reversals seed 1256748: 17237384713796637727ull -> 7312808826956410942ull
//   reversals seed 1466206: 8051512669614440492ull -> 530689963167553492ull
//   reversals seed 1675664: 10035345967738879916ull -> 12112377909513657835ull
//   reversals seed 1885122: 7858953636307963588ull -> 3665293177962884473ull
//   reversals seed 2094580: 9727890792210612443ull -> 4025084900241177990ull
//   reversals seed 2304038: 8464594916571686638ull -> 6755612848758393647ull
//   reversals seed 2513496: 1478492501554072033ull -> 7093898180937550550ull
//   reversals seed 2722954: 18044319188386340661ull -> 2546469377429772736ull
//   reversals seed 2932412: 14795760180158099621ull -> 13362766658111031207ull
//   reversals seed 3351328: 12029979131428919283ull -> 8773235263704951937ull
//   reversals seed 3560786: 17292637499524731507ull -> 7569237065870564546ull
//   chains seed 209460: 9800751460692316674ull -> 6641560926467217255ull (74 trades, 381 commands, 426 rows placed -> 73 trades, 385 commands, 434 rows placed)
//   chains seed 418918: 2033162760298087391ull -> 13962406580963650943ull (44 trades, 293 commands, 349 rows placed -> 47 trades, 306 commands, 349 rows placed)
//   chains seed 628376: 3066258265832884525ull -> 10788990368896222745ull (74 trades, 342 commands, 351 rows placed -> 80 trades, 361 commands, 403 rows placed)
//   chains seed 837834: 17976626526517250951ull -> 8250054751291764945ull (60 trades, 368 commands, 418 rows placed -> 46 trades, 360 commands, 410 rows placed)
//   chains seed 1047292: 10686979679433049454ull -> 18347514472159630612ull (38 trades, 363 commands, 382 rows placed -> 40 trades, 362 commands, 342 rows placed)
//   chains seed 1256750: 2862011423919039425ull -> 11640390416411257125ull (64 trades, 314 commands, 315 rows placed -> 66 trades, 316 commands, 314 rows placed)
//   chains seed 1466208: 3831880097590379572ull -> 1528856215308618991ull (82 trades, 386 commands, 420 rows placed -> 83 trades, 370 commands, 386 rows placed)
//   chains seed 1675666: 12680252031151115087ull -> 14010543823518635438ull (64 trades, 314 commands, 346 rows placed -> 70 trades, 341 commands, 340 rows placed)
//   chains seed 1885124: 4433442514945879207ull -> 14473926328172343938ull (60 trades, 362 commands, 336 rows placed -> 72 trades, 351 commands, 295 rows placed)
//   chains seed 2094582: 17468462564703429683ull -> 14749346172533753080ull (37 trades, 310 commands, 353 rows placed -> 36 trades, 316 commands, 367 rows placed)
//   chains seed 2304040: 12623315888950101148ull -> 2078714416337712235ull (64 trades, 345 commands, 358 rows placed -> 48 trades, 346 commands, 384 rows placed)
//   chains seed 2513498: 2883434956168009346ull -> 7020060724482186002ull (50 trades, 344 commands, 354 rows placed -> 61 trades, 341 commands, 368 rows placed)
//   chains seed 2722956: 7676912308629527529ull -> 14064046070311986601ull (67 trades, 341 commands, 375 rows placed -> 75 trades, 336 commands, 378 rows placed)
//   chains seed 2932414: 4663592643653421001ull -> 9107814110693291426ull (62 trades, 336 commands, 373 rows placed -> 64 trades, 337 commands, 369 rows placed)
//   chains seed 3141872: 6861284999482153858ull -> 13197651138179976789ull (91 trades, 358 commands, 419 rows placed -> 74 trades, 368 commands, 385 rows placed)
//   chains seed 3351330: 2759418038614498470ull -> 7944641276066221271ull (45 trades, 301 commands, 354 rows placed -> 49 trades, 316 commands, 349 rows placed)
//   chains seed 3560788: 12230891639422690187ull -> 8528154465985737637ull (61 trades, 363 commands, 426 rows placed -> 61 trades, 366 commands, 411 rows placed)
//   chains seed 3770246: 17709499046001609036ull -> 5886900236838808582ull (63 trades, 346 commands, 364 rows placed -> 73 trades, 345 commands, 307 rows placed)
// expectation corrected (#1366 and #1393, kTranscriptDigests, 3 of 108 values), harvested with PINEFORGE_V19E_HARVEST:
// every other row is retained byte for byte. No TradingView side: this table is the engine's own transcript; each
// changed row follows its member's own TradingView reading, named below with the first event that differs.
//   reversals seed 314187: 14091190204876426274ull -> 10532018226361300416ull
//     #1393 (calc_on_order_fills cascades that mix a close with entries): on a historical bar whose cascade already
//     holds four fills, one of them the reversal's close, the recalculation after the "o" fill places a market add
//     "B" on the side of the position. Before #1393 that add rested on the same bar at the bar's threshold; it now
//     waits for the next open, and the transcript diverges from that row. TradingView reading: #1393's first
//     strategy, where a close plus three re-entries fill on one bar and the fourth re-entry fills on the next.
//   reversals seed 523645: 14039441771294993667ull -> 9261212811871081174ull
//   reversals seed 2618225: 3671302620296151212ull -> 8415544522500129536ull
//     #1366 (same-side limit orders placed on one bar): a sell limit "S" and the less marketable sell limit "o" are
//     placed on one bar; at the next bar "S" is re-priced in place behind "o", which adds one replacement row to the
//     transcript. No fill, fill price or fill order moves. TradingView reading: tests/fixtures/limit_open_order_tv/,
//     where limit orders that trade at one open fill least marketable first.
// expectation corrected (#1403, kTranscriptDigests, 6 of 108 values), harvested with PINEFORGE_V19E_HARVEST on
// 958350ed with #1403: every other row is retained byte for byte. No TradingView side: this table is the engine's
// own transcript; each changed row follows #1403's TradingView reading, named below with the first event that differs.
//   reversals seed 314187: 10532018226361300416ull -> 12971801102664650346ull (callback 366, bar 201: a limit at 58)
//   reversals seed 1780393: 16789805862382256414ull -> 6506199432179095561ull (callback 304, bar 179: a limit at 103.75)
//   brackets seed 314188: 9258301915159761339ull -> 9083167117407535922ull (callback 412, bar 259: a limit at 32.75)
//   brackets seed 1780394: 8310990465588497821ull -> 92365095255897379ull (callback 32, bar 22: a limit at 104.75)
//   chains seed 314189: 18220617587370349330ull -> 7621912230946742646ull (callback 111, bar 84: a stop at 80.25)
//   chains seed 1780395: 11300291163130859423ull -> 13062527852293180367ull (callback 31, bar 20: a stop at 105.5)
//     #1403 (a strategy.close_all() called in the recalculation after an intrabar fill): in each row the first
//     event that differs is the close_all's AcceptedEvent ("__close__", a flatten born in that fill recalculation),
//     in the recalculation callback named after the row; no other event of that callback differs. Before #1403 the
//     close was accepted as a market order that waited for the next bar's open; it is now accepted at the next point
//     of the bar's path, as the limit or stop named after the row, and fills there. TradingView reading: #1403,
//     "TradingView: `close_all` closes the remaining contracts within the same bar, at the bar's next price point after the fill."
// expectation corrected (#1265 own-price limit, kTranscriptDigests, 54 of 108 values), harvested with
// PINEFORGE_V19E_HARVEST on e5ded677 (every value equal to the table) and on fb0e7ccb with #1265; every other
// value is retained byte for byte. Each moved value is a magnifier configuration: reversals 18, brackets 18,
// chains 18; 46 of them move the digest only, with counts unchanged.
//   reversals seed 209458: 9591748745479354768 -> 15963607886702470429 (125 trades, 379 commands, 419 rows placed -> 125 trades, 379 commands, 419 rows placed)
//   reversals seed 418916: 18227804134068960668 -> 8091262917137557599 (102 trades, 374 commands, 361 rows placed -> 102 trades, 374 commands, 361 rows placed)
//   reversals seed 628374: 16406548483396985596 -> 7385099271959895194 (133 trades, 411 commands, 404 rows placed -> 131 trades, 411 commands, 402 rows placed)
//   reversals seed 837832: 9502117750668351073 -> 10114616019990492641 (88 trades, 401 commands, 368 rows placed -> 88 trades, 401 commands, 368 rows placed)
//   reversals seed 1047290: 3581026100185056652 -> 2212537231583873206 (137 trades, 390 commands, 398 rows placed -> 137 trades, 390 commands, 398 rows placed)
//   reversals seed 1256748: 7312808826956410942 -> 636517040445813900 (114 trades, 405 commands, 377 rows placed -> 114 trades, 405 commands, 377 rows placed)
//   reversals seed 1466206: 530689963167553492 -> 13073505909602847889 (154 trades, 387 commands, 435 rows placed -> 154 trades, 387 commands, 435 rows placed)
//   reversals seed 1675664: 12112377909513657835 -> 11998016704325299117 (117 trades, 406 commands, 435 rows placed -> 117 trades, 406 commands, 435 rows placed)
//   reversals seed 1885122: 3665293177962884473 -> 4784566319748777334 (127 trades, 396 commands, 403 rows placed -> 127 trades, 396 commands, 403 rows placed)
//   reversals seed 2094580: 4025084900241177990 -> 5618162178361206922 (91 trades, 384 commands, 349 rows placed -> 91 trades, 384 commands, 349 rows placed)
//   reversals seed 2304038: 6755612848758393647 -> 11420827730601343341 (162 trades, 409 commands, 437 rows placed -> 162 trades, 409 commands, 437 rows placed)
//   reversals seed 2513496: 7093898180937550550 -> 4540070106359817841 (103 trades, 396 commands, 385 rows placed -> 103 trades, 396 commands, 385 rows placed)
//   reversals seed 2722954: 2546469377429772736 -> 4012004065909791323 (136 trades, 388 commands, 436 rows placed -> 136 trades, 388 commands, 436 rows placed)
//   reversals seed 2932412: 17170023618775694055 -> 276538360279035951 (90 trades, 366 commands, 328 rows placed -> 90 trades, 366 commands, 328 rows placed)
//   reversals seed 3141870: 15947167675599042119 -> 14540535801965118841 (66 trades, 347 commands, 260 rows placed -> 66 trades, 347 commands, 260 rows placed)
//   reversals seed 3351328: 8773235263704951937 -> 4814878020950589284 (101 trades, 414 commands, 364 rows placed -> 101 trades, 414 commands, 364 rows placed)
//   reversals seed 3560786: 7569237065870564546 -> 12710902862712603129 (154 trades, 403 commands, 453 rows placed -> 154 trades, 403 commands, 453 rows placed)
//   reversals seed 3770244: 7086626550256878961 -> 5957015840712485224 (34 trades, 321 commands, 226 rows placed -> 34 trades, 321 commands, 226 rows placed)
//   brackets seed 209459: 2122332998045040402 -> 8175539968558577945 (78 trades, 581 commands, 675 rows placed -> 78 trades, 581 commands, 675 rows placed)
//   brackets seed 418917: 890480331724887208 -> 14147530256241345533 (82 trades, 510 commands, 570 rows placed -> 82 trades, 510 commands, 570 rows placed)
//   brackets seed 628375: 757676259300722608 -> 4100113004747363833 (95 trades, 581 commands, 773 rows placed -> 95 trades, 581 commands, 773 rows placed)
//   brackets seed 837833: 4817558331581157761 -> 15474735833756717211 (68 trades, 551 commands, 570 rows placed -> 68 trades, 551 commands, 570 rows placed)
//   brackets seed 1047291: 13702163716483464089 -> 11666570256639280533 (82 trades, 519 commands, 685 rows placed -> 82 trades, 519 commands, 685 rows placed)
//   brackets seed 1256749: 17959885725592752970 -> 13032953294932720351 (63 trades, 510 commands, 419 rows placed -> 63 trades, 510 commands, 419 rows placed)
//   brackets seed 1466207: 6810208374227182394 -> 15329079760512252055 (88 trades, 544 commands, 637 rows placed -> 88 trades, 544 commands, 637 rows placed)
//   brackets seed 1675665: 15452857394145661698 -> 18389287007689843696 (68 trades, 551 commands, 625 rows placed -> 68 trades, 551 commands, 625 rows placed)
//   brackets seed 1885123: 4457749337444632677 -> 636965440428736405 (71 trades, 533 commands, 678 rows placed -> 71 trades, 533 commands, 678 rows placed)
//   brackets seed 2094581: 8882123206904062422 -> 13597205617190847725 (69 trades, 538 commands, 608 rows placed -> 69 trades, 538 commands, 608 rows placed)
//   brackets seed 2304039: 3636707577617913377 -> 17878715456972309114 (85 trades, 597 commands, 683 rows placed -> 85 trades, 597 commands, 683 rows placed)
//   brackets seed 2513497: 10483945677323692416 -> 3127904396444643871 (79 trades, 517 commands, 527 rows placed -> 79 trades, 517 commands, 527 rows placed)
//   brackets seed 2722955: 6210801563266851763 -> 14099321224180922980 (75 trades, 535 commands, 721 rows placed -> 75 trades, 535 commands, 721 rows placed)
//   brackets seed 2932413: 39206378151905991 -> 11517478681220811119 (75 trades, 529 commands, 571 rows placed -> 75 trades, 529 commands, 571 rows placed)
//   brackets seed 3141871: 3349905697280277135 -> 15494256872030988845 (85 trades, 534 commands, 585 rows placed -> 85 trades, 534 commands, 585 rows placed)
//   brackets seed 3351329: 5966889128617964079 -> 3014365064072414783 (74 trades, 545 commands, 582 rows placed -> 74 trades, 545 commands, 582 rows placed)
//   brackets seed 3560787: 15123366293397074726 -> 17141473299950284823 (77 trades, 508 commands, 590 rows placed -> 77 trades, 508 commands, 590 rows placed)
//   brackets seed 3770245: 4880364996188168172 -> 15110306083397314230 (74 trades, 520 commands, 580 rows placed -> 74 trades, 520 commands, 580 rows placed)
//   chains seed 209460: 6641560926467217255 -> 7678392072455189824 (73 trades, 385 commands, 434 rows placed -> 73 trades, 385 commands, 434 rows placed)
//   chains seed 418918: 13962406580963650943 -> 15144273613470738713 (47 trades, 306 commands, 349 rows placed -> 47 trades, 306 commands, 349 rows placed)
//   chains seed 628376: 10788990368896222745 -> 8625222275765546454 (80 trades, 361 commands, 403 rows placed -> 80 trades, 361 commands, 403 rows placed)
//   chains seed 837834: 8250054751291764945 -> 1960345103301545049 (46 trades, 360 commands, 410 rows placed -> 46 trades, 360 commands, 410 rows placed)
//   chains seed 1047292: 18347514472159630612 -> 18196604167076608920 (40 trades, 362 commands, 342 rows placed -> 38 trades, 360 commands, 341 rows placed)
//   chains seed 1256750: 11640390416411257125 -> 16503993146867183249 (66 trades, 316 commands, 314 rows placed -> 67 trades, 316 commands, 313 rows placed)
//   chains seed 1466208: 1528856215308618991 -> 17982639006912274758 (83 trades, 370 commands, 386 rows placed -> 82 trades, 369 commands, 386 rows placed)
//   chains seed 1675666: 14010543823518635438 -> 6640484466982752433 (70 trades, 341 commands, 340 rows placed -> 70 trades, 341 commands, 340 rows placed)
//   chains seed 1885124: 14473926328172343938 -> 12944258810656197323 (72 trades, 351 commands, 295 rows placed -> 80 trades, 354 commands, 302 rows placed)
//   chains seed 2094582: 14749346172533753080 -> 11417299222878273688 (36 trades, 316 commands, 367 rows placed -> 36 trades, 316 commands, 367 rows placed)
//   chains seed 2304040: 2078714416337712235 -> 1438327525675433207 (48 trades, 346 commands, 384 rows placed -> 58 trades, 339 commands, 376 rows placed)
//   chains seed 2513498: 7020060724482186002 -> 7483301920763174606 (61 trades, 341 commands, 368 rows placed -> 61 trades, 341 commands, 368 rows placed)
//   chains seed 2722956: 14064046070311986601 -> 13374301867104577084 (75 trades, 336 commands, 378 rows placed -> 75 trades, 336 commands, 379 rows placed)
//   chains seed 2932414: 9107814110693291426 -> 3593824299231441662 (64 trades, 337 commands, 369 rows placed -> 64 trades, 337 commands, 369 rows placed)
//   chains seed 3141872: 13197651138179976789 -> 11778975157406723576 (74 trades, 368 commands, 385 rows placed -> 74 trades, 368 commands, 385 rows placed)
//   chains seed 3351330: 7944641276066221271 -> 17113988342029347009 (49 trades, 316 commands, 349 rows placed -> 49 trades, 316 commands, 347 rows placed)
//   chains seed 3560788: 8528154465985737637 -> 8596312864965935215 (61 trades, 366 commands, 411 rows placed -> 61 trades, 366 commands, 411 rows placed)
//   chains seed 3770246: 5886900236838808582 -> 14499119975113870753 (73 trades, 345 commands, 307 rows placed -> 73 trades, 345 commands, 307 rows placed)
//     #1265 (a limit priced inside the bar that a later sample of the magnifier's synthesized one-price path
//     crosses): a strategy.order limit and the limit leg of a strategy.exit now fill at their own price, as entry
//     limits already did (block "#1265 level fill" above), not at the crossing sample's price. No TradingView
//     side: this table is the engine's own transcript.
// expectation corrected (members merged since the last re-record, kTranscriptDigests, 3 of 108 values), harvested with
// PINEFORGE_V19E_HARVEST on this tree; every other value is retained byte for byte. Each moved value is a magnifier
// configuration, with counts unchanged.
//   reversals seed 209458: 15963607886702470429 -> 10117381973880328361 (125 trades, 379 commands, 419 rows placed -> 125 trades, 379 commands, 419 rows placed)
//   reversals seed 1675664: 11998016704325299117 -> 9253320857786472986 (117 trades, 406 commands, 435 rows placed -> 117 trades, 406 commands, 435 rows placed)
//   brackets seed 1885123: 636965440428736405 -> 7026890839467992235 (71 trades, 533 commands, 678 rows placed -> 71 trades, 533 commands, 678 rows placed)
//     The three moved digests are hash folds of a member change between the last re-record and this tree; in each
//     run the first bar that differs is bar 320. No TradingView side: this table is the engine's own transcript.
// expectation corrected (open-order mirror fields, kTranscriptDigests, 108 of 108 values),
// harvested with PINEFORGE_V19E_HARVEST on this tree. Open-order mirror rows now report each
// order's own reserved units (quantity_reservation_units) and an exit's requested percentage
// (requested_qty_percent), and the transcript folds the mirror row byte for byte. Only the
// mirror readbacks and the folds over them move: commands, working requests, position, errors,
// every closed-trade field, the equity curve and the market-admission journal are unchanged on
// all 108 runs, and so are the trades, commands and rows placed below. No TradingView side:
// this table is the engine's own transcript.
// The order machine books these scripts' orders; no adapter row is placed.
// 40 scripts end early, derived from rule 5: an entry for the other side under the id of an order that still waits is refused
// Each value is this engine's own digest of one generated script's transcript, derived from
// its runs, not measured. In the transcript a close's fill carries its order's own id (docs/order-machine.md :90).
// expectation corrected (kTranscriptDigests, 22 of 108 values), harvested with PINEFORGE_V19E_HARVEST on this tree.
// An exit by a distance now gets its place in the queue when its lot opens, as an exit by a fixed price
// did (measured on TradingView with owned scripts, 2026-12-22). The digest folds that place.
// Commands are unchanged in every run and closed trade counts in all but one: chains seed 1885124, 58 trades -> 57.
// There two exits meet at one price and now fill in the other order: the same lots, price, units and profit.
// expectation corrected (#1698, kTranscriptDigests, 8 of 108 values), harvested with PINEFORGE_V19E_HARVEST on this tree.
// The size of a margin call now divides the missing money, without rounding it first, by the declared margin
// (recorded on TradingView), so a call can sell another number of units. Trade and command counts are unchanged
// in every run. No TradingView side: this table is the engine's own transcript.
// expectation corrected (kTranscriptDigests, 108 of 108 values), because the C record of a waiting
// order names the order's own number, the bar and the cause of its call and the units of the call
// itself again, as in 1.16.0 (docs/pages/live-surface.md, "`incarnation` identifies the order").
// The equity beside it adds up gains and losses apart (CHANGELOG.md, "add up gains and losses
// apart"), which moves last digits. In the 24 runs with process_orders_on_close the round on the
// close takes a number of its own in each bar, so the events have higher ones. In chains seed
// 1989853 a trail starts at the price at which a limit fills, and the fill stands first now: "the
// limits that are due there go first" (include/pineforge/native_run_spec.hpp). Before, the start
// was written at once and the fills of a round behind it. This host hears of each fill in its turn
// since "Let a program's first order trade in the same place as every later one". Trades, commands
// and errors did not move in any run.
// expectation corrected (kTranscriptDigests, 76 of 108 values), harvested with PINEFORGE_V19E_HARVEST on this tree,
// because a lot's best and worst return in percent are worked out from its prices and one unit (recorded), so they
// move by at most 5e-8 of their value. Trades, commands and errors did not move in any run.
constexpr std::uint64_t kTranscriptDigests[] = {
    16015573557141432933ull,  // reversals seed 104729, 89 trades, 384 commands
    16239743961089378678ull,  // reversals seed 209458, 34 trades, 109 commands, error: Error on bar 75: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    11091406086395688527ull,  // reversals seed 314187, 16 trades, 63 commands, error: Error on bar 28: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    12613381834829598359ull,  // reversals seed 418916, 56 trades, 212 commands, error: Error on bar 182: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    11938636456108982806ull,  // reversals seed 523645, 104 trades, 418 commands
    8987487378767027379ull,  // reversals seed 628374, 138 trades, 412 commands
    17223561091527102725ull,  // reversals seed 733103, 139 trades, 379 commands
    4448246027683686425ull,  // reversals seed 837832, 91 trades, 395 commands
    2694156903895522589ull,  // reversals seed 942561, 4 trades, 18 commands, error: Error on bar 10: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    4024625516123347311ull,  // reversals seed 1047290, 140 trades, 377 commands
    4087602073031122402ull,  // reversals seed 1152019, 116 trades, 333 commands, error: Error on bar 279: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    16021566975065742701ull,  // reversals seed 1256748, 101 trades, 399 commands
    5677376019555413752ull,  // reversals seed 1361477, 97 trades, 407 commands
    16551264761148681718ull,  // reversals seed 1466206, 145 trades, 380 commands
    1961831588047244581ull,  // reversals seed 1570935, 59 trades, 184 commands, error: Error on bar 148: The 'strategy.order' call already generated an order with the 'o' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    15122632497800647823ull,  // reversals seed 1675664, 107 trades, 408 commands
    1717083604726724419ull,  // reversals seed 1780393, 151 trades, 590 commands
    18063982142060828848ull,  // reversals seed 1885122, 120 trades, 382 commands
    12514802027571373506ull,  // reversals seed 1989851, 153 trades, 401 commands
    11471218577241916338ull,  // reversals seed 2094580, 95 trades, 370 commands
    3729403090273056852ull,  // reversals seed 2199309, 48 trades, 185 commands, error: Error on bar 162: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    4401041003222740213ull,  // reversals seed 2304038, 152 trades, 414 commands
    15147457522920136697ull,  // reversals seed 2408767, 82 trades, 246 commands, error: Error on bar 194: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    14318205122823896094ull,  // reversals seed 2513496, 102 trades, 399 commands
    12510115731463212588ull,  // reversals seed 2618225, 112 trades, 412 commands
    16225714832827553317ull,  // reversals seed 2722954, 25 trades, 90 commands, error: Error on bar 74: The 'strategy.order' call already generated an order with the 'o' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    17428355793875517967ull,  // reversals seed 2827683, 101 trades, 385 commands
    10794028167396426563ull,  // reversals seed 2932412, 92 trades, 366 commands
    12227392836773599705ull,  // reversals seed 3037141, 37 trades, 141 commands, error: Error on bar 118: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    1469186309228250161ull,  // reversals seed 3141870, 78 trades, 350 commands
    14774847983181737772ull,  // reversals seed 3246599, 101 trades, 305 commands, error: Error on bar 208: The 'strategy.order' call already generated an order with the 'o' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    7221601198582828194ull,  // reversals seed 3351328, 22 trades, 120 commands, error: Error on bar 103: The 'strategy.order' call already generated an order with the 'o' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    10799167220960330119ull,  // reversals seed 3456057, 91 trades, 375 commands
    3768840929998195845ull,  // reversals seed 3560786, 38 trades, 93 commands, error: Error on bar 79: The 'strategy.order' call already generated an order with the 'o' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'o' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    6851324252129516436ull,  // reversals seed 3665515, 131 trades, 392 commands
    128705737659162832ull,  // reversals seed 3770244, 77 trades, 385 commands
    9725088169414430763ull,  // brackets seed 104730, 66 trades, 544 commands
    6263505509828545483ull,  // brackets seed 209459, 70 trades, 595 commands
    3814188685626244250ull,  // brackets seed 314188, 126 trades, 815 commands
    1902380914844328017ull,  // brackets seed 418917, 63 trades, 556 commands
    15870767326017422996ull,  // brackets seed 523646, 64 trades, 529 commands
    13253626083795168243ull,  // brackets seed 628375, 87 trades, 582 commands
    10135931031713530047ull,  // brackets seed 733104, 98 trades, 576 commands
    6733469113266843673ull,  // brackets seed 837833, 61 trades, 501 commands
    11959057912838406259ull,  // brackets seed 942562, 74 trades, 489 commands
    5852265723062176304ull,  // brackets seed 1047291, 78 trades, 527 commands
    15667029388150956670ull,  // brackets seed 1152020, 71 trades, 592 commands
    17679123332831414905ull,  // brackets seed 1256749, 61 trades, 488 commands
    1876264852399953568ull,  // brackets seed 1361478, 58 trades, 530 commands
    4997734711177892604ull,  // brackets seed 1466207, 70 trades, 574 commands
    4859330024649414109ull,  // brackets seed 1570936, 65 trades, 537 commands
    11288105241730920030ull,  // brackets seed 1675665, 62 trades, 553 commands
    2156562168477295588ull,  // brackets seed 1780394, 74 trades, 676 commands
    4645597275893139860ull,  // brackets seed 1885123, 71 trades, 570 commands
    11503445484927077571ull,  // brackets seed 1989852, 71 trades, 564 commands
    3153919037448285222ull,  // brackets seed 2094581, 65 trades, 536 commands
    618763269917546432ull,  // brackets seed 2199310, 79 trades, 508 commands
    16416089202171321816ull,  // brackets seed 2304039, 81 trades, 575 commands
    10347964981740650292ull,  // brackets seed 2408768, 69 trades, 593 commands
    17294521427814956729ull,  // brackets seed 2513497, 80 trades, 526 commands
    2868579826964939448ull,  // brackets seed 2618226, 51 trades, 513 commands
    1343727482234228351ull,  // brackets seed 2722955, 81 trades, 531 commands
    16256209267662659154ull,  // brackets seed 2827684, 66 trades, 565 commands
    18253594806389094393ull,  // brackets seed 2932413, 66 trades, 535 commands
    4864532960617800618ull,  // brackets seed 3037142, 50 trades, 525 commands
    14606756078595473319ull,  // brackets seed 3141871, 70 trades, 569 commands
    1409406019087301184ull,  // brackets seed 3246600, 93 trades, 671 commands
    5296057135460790280ull,  // brackets seed 3351329, 81 trades, 565 commands
    2272633246948779165ull,  // brackets seed 3456058, 68 trades, 548 commands
    12180919289994518233ull,  // brackets seed 3560787, 75 trades, 508 commands
    6310686088286795302ull,  // brackets seed 3665516, 66 trades, 509 commands
    4705959613647680084ull,  // brackets seed 3770245, 82 trades, 514 commands
    13012158979373869757ull,  // chains seed 104731, 45 trades, 258 commands, error: Error on bar 266: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    12840517826185294910ull,  // chains seed 209460, 5 trades, 16 commands, error: Error on bar 13: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    8845539175834939075ull,  // chains seed 314189, 20 trades, 87 commands, error: Error on bar 68: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    2669391044947222201ull,  // chains seed 418918, 27 trades, 234 commands, error: Error on bar 242: The 'strategy.order' call already generated an order with the 'R2' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    8617018610309901095ull,  // chains seed 523647, 21 trades, 143 commands, error: Error on bar 150: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    2077422712441885024ull,  // chains seed 628376, 52 trades, 222 commands, error: Error on bar 198: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    911623562776535959ull,  // chains seed 733105, 19 trades, 92 commands, error: Error on bar 76: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    10502416695805386099ull,  // chains seed 837834, 44 trades, 358 commands
    670387466320258187ull,  // chains seed 942563, 22 trades, 96 commands, error: Error on bar 92: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    14473180301421896858ull,  // chains seed 1047292, 56 trades, 352 commands
    12247228292670803843ull,  // chains seed 1152021, 21 trades, 103 commands, error: Error on bar 94: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    9493991560965873327ull,  // chains seed 1256750, 9 trades, 41 commands, error: Error on bar 36: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    16675805226047934439ull,  // chains seed 1361479, 29 trades, 126 commands, error: Error on bar 133: The 'strategy.order' call already generated an order with the 'R2' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    1661297427074727548ull,  // chains seed 1466208, 27 trades, 168 commands, error: Error on bar 128: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    13366072109817523365ull,  // chains seed 1570937, 65 trades, 357 commands
    3667632639479552584ull,  // chains seed 1675666, 63 trades, 322 commands
    16797691967502695857ull,  // chains seed 1780395, 11 trades, 63 commands, error: Error on bar 41: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    332481826713741126ull,  // chains seed 1885124, 57 trades, 250 commands, error: Error on bar 226: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    4999346676698946715ull,  // chains seed 1989853, 20 trades, 104 commands, error: Error on bar 97: The 'strategy.order' call already generated an order with the 'R2' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    9790129863473658970ull,  // chains seed 2094582, 21 trades, 184 commands, error: Error on bar 180: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    2505124072725512885ull,  // chains seed 2199311, 41 trades, 316 commands
    5483305033386159618ull,  // chains seed 2304040, 62 trades, 344 commands, error: Error on bar 315: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    18375985633960049363ull,  // chains seed 2408769, 57 trades, 299 commands, error: Error on bar 274: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    9618149130454567373ull,  // chains seed 2513498, 43 trades, 334 commands
    10351959128588868276ull,  // chains seed 2618227, 44 trades, 316 commands, error: Error on bar 281: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    1494903990542668872ull,  // chains seed 2722956, 65 trades, 358 commands
    10927775158923294897ull,  // chains seed 2827685, 35 trades, 136 commands, error: Error on bar 139: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    8464292363682034477ull,  // chains seed 2932414, 16 trades, 138 commands, error: Error on bar 139: The 'strategy.order' call already generated an order with the 'R2' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    18377617424127051229ull,  // chains seed 3037143, 53 trades, 291 commands, error: Error on bar 284: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    11061188806873909523ull,  // chains seed 3141872, 85 trades, 369 commands
    17395556835747512837ull,  // chains seed 3246601, 63 trades, 411 commands
    5863461336164346068ull,  // chains seed 3351330, 19 trades, 114 commands, error: Error on bar 119: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    4860027400352750676ull,  // chains seed 3456059, 2 trades, 12 commands, error: Error on bar 10: The 'strategy.order' call already generated an order with the 'R1' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    17679110474132387744ull,  // chains seed 3560788, 5 trades, 34 commands, error: Error on bar 27: The 'strategy.order' call already generated an order with the 'R2' ID in the 'short' direction, which cannot be changed to 'long'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'long' order.
    6340748756463551276ull,  // chains seed 3665517, 15 trades, 80 commands, error: Error on bar 76: The 'strategy.order' call already generated an order with the 'R1' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R1' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
    16082923760047283773ull,  // chains seed 3770246, 59 trades, 287 commands, error: Error on bar 271: The 'strategy.order' call already generated an order with the 'R2' ID in the 'long' direction, which cannot be changed to 'short'. Cancel the existing 'R2' order and create a new order in the desired direction, or specify a different 'id' for the 'short' order.
};
