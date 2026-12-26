// Source publication: the values tests/test_publication_witness.cpp pins, one
// row per run of its battery (name, digest, source folds, closed trades,
// recorded broker-state hash rows).
// Harvested on 6c081f5d, re-harvested once for the cached-view v4 fold,
// once for the whole-lot close, once for adapter hash cleanup, once for
// the post-fill margin path and once for the state copy of a bar that is
// calculated once: see the provenance note in the test.
// Generated -- never edit a row by hand.
// Pending-entry order handling re-harvested it the same way on its tree (21 of 156 runs move;
// see the lane's hash commit for why each moves):
//   ConfigFlags113: digest 0x2a4b7804a0a3e27e -> 0xb0d7186d612e1063
//   ConfigFlags113M: digest 0x88c14690db445933 -> 0x066c20032094d9bf
//   Storm01: digest 0x75c523aefe67f41a -> 0x2940f65451a3189f
//   Storm01M: digest 0x5ea8235c86419d28 -> 0xbfc8780fbe24d51c
//   Storm06: digest 0x52fe595453aed8f6 -> 0x4053ebf00e230b53
//   Storm06M: digest 0x570cecdbe9d2d0c0 -> 0x4d4c9f8c75e1901b
//   Storm09: digest 0xe0004089dbf5f4ae -> 0x09195d4f14ec28dd
//   Storm09M: digest 0x977b07e1c905757a -> 0x5a6cd7deec2033ff
//   Storm10: digest 0xe7a0f75a29b2bd10 -> 0x7ae3261a9cbdeff3
//   Storm10M: digest 0xf3739b7278c799f2 -> 0x03595faccb3309cd
//   Storm11: digest 0x144d68a22896e3bf -> 0xf46684d86365208a, trades 24 -> 22
//   Storm11M: digest 0xcbb7769e3a9bf7c6 -> 0xb5205907e08e01bf, trades 24 -> 22
//   Storm13: digest 0x327d8e77ac1de02c -> 0xde3f322bf0c59a98
//   Storm13M: digest 0x6d1a8b0e3f3199b3 -> 0xf7d902eba9385f60
//   Storm17M: digest 0x00de1819d109b846 -> 0x46e2d77c04f174e3
//   Storm18: digest 0xcb801349463a0b9a -> 0xe7e874c21bf9c5fc
//   Storm18M: digest 0xc661ff254ed1d0b0 -> 0x75b39ccdb9b4542d
//   Storm19: digest 0x33d7bba6e955b14a -> 0x8c49334fb012a382
//   Storm19M: digest 0x6e51f913b73007d5 -> 0x83ea12d967fea7e7
//   Storm22: digest 0xce56d5badb05638c -> 0xda5de455f464504d
//   Storm22M: digest 0xa8b971a9116eb495 -> 0xfdaa191a97b50614
// FIFO entry-quantity reservation moves the closed trades of 12 runs and the source folds
// of Storm17 and Storm17M (integrated source rules: the behaviour half of its hash step ab297364,
// harvested on the integrated tree, every value equal to the lane's); every
// digest moves once, in the integrated source rules v19 hash correction:
//   Storm04: trades 20 -> 22
//   Storm04M: trades 20 -> 22
//   Storm07: trades 15 -> 13
//   Storm07M: trades 15 -> 13
//   Storm17: folds 82 -> 86, trades 21 -> 23
//   Storm17M: folds 77 -> 80, trades 17 -> 18
//   Storm18: trades 25 -> 23
//   Storm18M: trades 25 -> 23
//   Storm19: trades 22 -> 23
//   Storm19M: trades 22 -> 23
//   Storm23: trades 27 -> 26
//   Storm23M: trades 27 -> 26
// Cash-fee sizing moves the closed trades of five runs (integrated source rules: the behaviour
// half of its hash step 214c082c, harvested on the integrated tree, each value
// equal to the corrected tree's; its Config03 50 -> 48 was already pinned with
// the post-fill margin correction); every digest moves once, in the integrated source rules v19 hash correction:
//   ConfigFlags103: trades 65 -> 63
//   Config03M: trades 48 -> 44
//   ConfigFlags103M: trades 66 -> 65
//   ConfigFlags104: trades 12 -> 13
//   ConfigFlags104M: trades 12 -> 13
// expectation corrected (integrated source rules v19 hash correction, 156 values over 156 rows), because the integrated tree's picks move v19 hash values inside the unreleased epoch: source hash cleanup's hash step (the Pine host's excursion model leaves the source-layer fold; a FIFO exit reserves its own entry's quantity), the current execution order correction's new transient coof_fill_forced_ fold and the post-fill margin correction's post-fill margin waypoint and cash-fee sizing's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since the pending-entry timestamp correction (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; the source folds, closed trades and recorded rows did not move:
//   Config01: digest 0x13599d44631228e2ull -> 0xb668af594ea2f5d9ull [H-THIN]
//   ConfigFlags101: digest 0x9d75aa3c41307c6aull -> 0xe7f27c137f45ac4bull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Config01M: digest 0x3ebbd6d78581edeaull -> 0x1efcbeef8aa1dc6dull [H-THIN]
//   ConfigFlags101M: digest 0x347646d359e21807ull -> 0xbee912e49e616f4eull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Config02: digest 0x6dde6b5c5440d715ull -> 0x341cf20ba6b96fc3ull [H-THIN]
//   ConfigFlags102: digest 0x91619a8b469ea6aeull -> 0xef9792602fc551c1ull [H-THIN]
//   Config02M: digest 0xd04764a2d7139486ull -> 0x4983b8719bbfd192ull [H-THIN]
//   ConfigFlags102M: digest 0x854413a4a59d0d33ull -> 0xeed018756d1228e9ull [H-THIN]
//   Config03: digest 0x461a919ebdcd41e9ull -> 0x0fc93105580e996eull [PAR-MARGIN-2, H-THIN, PAR-CASHFEE]
//   ConfigFlags103: digest 0xcf60de51b3acfcc3ull -> 0x9e412b4fb357ae55ull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Config03M: digest 0x4511d5cd864e706full -> 0x2e2ff1ccdf841c8dull [H-THIN, PAR-CASHFEE]
//   ConfigFlags103M: digest 0xdd7937eb65073a91ull -> 0xa68e0a951db111ddull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Config04: digest 0xa0a03448564c9be0ull -> 0x63aa9da27d89b846ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags104: digest 0xaf23be135bf66e22ull -> 0xefbb1c6bfcb31f17ull [H-THIN, PAR-CASHFEE]
//   Config04M: digest 0xe0f138c9c848b160ull -> 0xba3069b5b515a320ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags104M: digest 0xbf637ed723b215beull -> 0x0b1d2d1d8096f6b9ull [H-THIN, PAR-CASHFEE]
//   Config05: digest 0x17fc80e7cecd9737ull -> 0x705de70e2d70af67ull [H-THIN]
//   ConfigFlags105: digest 0x270ebbdd8cfa9d63ull -> 0x69dac2f5ec1d400cull [H-THIN]
//   Config05M: digest 0x3e5a9fcbb1fdcd5eull -> 0x7f5b8acc384eb6daull [H-THIN]
//   ConfigFlags105M: digest 0x680bdc701517be1aull -> 0x3e23588769a2f97bull [H-THIN]
//   Config06: digest 0x19f57666c4c34f11ull -> 0x9f061ce6918f93c5ull [H-THIN]
//   ConfigFlags106: digest 0x006c443d5ac275d3ull -> 0xb5e0aaa404ca93b3ull [H-THIN]
//   Config06M: digest 0x9b6058dc837818a5ull -> 0x1ef42058337147b8ull [H-THIN]
//   ConfigFlags106M: digest 0xdd38d808b0b2005full -> 0x3f82500e8ed30156ull [H-THIN]
//   Config07: digest 0xd91ff183f38d87ceull -> 0x86c366bc672888faull [H-THIN, PAR-CASHFEE]
//   ConfigFlags107: digest 0x579a2bc891f60711ull -> 0xbe9ea2687b1b417aull [H-THIN, PAR-CASHFEE]
//   Config07M: digest 0x4225ca6a6ba7619eull -> 0x0bdf3ca651b69092ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags107M: digest 0xca1facefefeb3fceull -> 0x2a5b0d3d56b2cd03ull [H-THIN, PAR-CASHFEE]
//   Config08: digest 0x904781b92a51efd9ull -> 0xa23953fc578a6b43ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags108: digest 0xccc9a3e471b37be3ull -> 0x10e8434816e387afull [H-THIN]
//   Config08M: digest 0xf227bccff87ad1d6ull -> 0x1f60bb9c965465d8ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags108M: digest 0xf38c8ecf14fb7075ull -> 0x2271fc69af564e4cull [H-THIN]
//   Config09: digest 0xc4943ac1cca48c3eull -> 0x9360d69c97c9db7bull [H-THIN, PAR-CASHFEE]
//   ConfigFlags109: digest 0x33cf69335b29701full -> 0x30a8c80d3bd0ad61ull [H-THIN, PAR-CASHFEE]
//   Config09M: digest 0xd60f90586ad5c873ull -> 0x9e5b912398d35af8ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags109M: digest 0xc446a8edce72ed55ull -> 0x5a3876b995a66c76ull [H-THIN, PAR-CASHFEE]
//   Config10: digest 0xd207636458a7977dull -> 0x18f9e53074280722ull [H-THIN]
//   ConfigFlags110: digest 0x1be5ae2e695135fdull -> 0x248ead6c9dbf66b7ull [H-THIN, PAR-CASHFEE]
//   Config10M: digest 0x9e63b9317b0ee761ull -> 0x4be74baf8fc46644ull [H-THIN]
//   ConfigFlags110M: digest 0x7aabfb779282bb56ull -> 0x54a9f81cdce9d069ull [H-THIN, PAR-CASHFEE]
//   Config11: digest 0x777e1f3e0fba2d04ull -> 0xb150c52332d168ffull [H-THIN]
//   ConfigFlags111: digest 0x4722a0ba517a8698ull -> 0x32f4fb6b779cc554ull [H-THIN]
//   Config11M: digest 0x33ccb718a4da671eull -> 0xc8005b52c87cf782ull [H-THIN]
//   ConfigFlags111M: digest 0xd39fafb2fda05ff0ull -> 0xdb5300166665f9c1ull [H-THIN]
//   Config12: digest 0x4b461c21259a2e32ull -> 0xc51092de174909d7ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags112: digest 0x87321f2899dad267ull -> 0x68af9f1a740c44e9ull [H-THIN]
//   Config12M: digest 0xd27a9a9ee92fb498ull -> 0x3edbdba7792b3233ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags112M: digest 0xa9764e2ca9500901ull -> 0xfd4565803d79a56bull [H-THIN]
//   Config13: digest 0x5c4aa53ee5c2d4b9ull -> 0x254b2221a515f9e7ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags113: digest 0xb0d7186d612e1063ull -> 0x6c6163d6eb022517ull [H-THIN, PAR-CASHFEE]
//   Config13M: digest 0x5ba51d9728c119b8ull -> 0x2e78fa9fbc049dedull [H-THIN, PAR-CASHFEE]
//   ConfigFlags113M: digest 0x066c20032094d9bfull -> 0x6e9f5a9ece8a9c58ull [H-THIN, PAR-CASHFEE]
//   Config14: digest 0x6e95423cd9f2042aull -> 0x523695406e13e23cull [H-THIN, PAR-CASHFEE]
//   ConfigFlags114: digest 0x96a34f2bb0dc2df1ull -> 0x65aeb7fa3c3ab6bfull [H-THIN, PAR-CASHFEE]
//   Config14M: digest 0x3c6809a3326959b5ull -> 0x9a3809499b3623c6ull [H-THIN, PAR-CASHFEE]
//   ConfigFlags114M: digest 0xb11d614113e0ee96ull -> 0x63e140a82186a98dull [H-THIN, PAR-CASHFEE]
//   Config15: digest 0x9072bdfaf315f3b2ull -> 0xad1c7175dc94f6bcull [H-THIN]
//   ConfigFlags115: digest 0x9049c3bebf6874f2ull -> 0x0141076a069b89e3ull [H-THIN]
//   Config15M: digest 0x21730b1c555a3119ull -> 0x1344d28fa92876b9ull [H-THIN]
//   ConfigFlags115M: digest 0x2af33a20163cc455ull -> 0xd8441700cc46211dull [H-THIN]
//   Config16: digest 0x5b7b329438d68317ull -> 0x2533d8cb0bd677c4ull [H-THIN]
//   ConfigFlags116: digest 0x112cac461ad5e409ull -> 0xf6100c192c1b1a47ull [H-THIN, PAR-CASHFEE]
//   Config16M: digest 0x74174f7e187f36a9ull -> 0xfff00bd45398ff09ull [H-THIN]
//   ConfigFlags116M: digest 0xfee39f4d6acb5dd9ull -> 0x4e9b7658af4a3968ull [H-THIN, PAR-CASHFEE]
//   CloseAllThenEntry: digest 0x64d991ad87b59143ull -> 0xc9a6feca41e82e29ull [H-THIN]
//   CloseAllThenEntryM: digest 0x768b725ffcc7ca57ull -> 0xd0aa4f83cfd909c6ull [H-THIN]
//   Reversals: digest 0xf5db5c66ecd1dbd2ull -> 0x23a3b43853bb2e1aull [H-THIN]
//   ReversalsM: digest 0x36b59c9ef1737981ull -> 0x29160b951dc12d18ull [H-THIN]
//   SameBarBatch: digest 0x13e5941fa9151818ull -> 0x67372c2ba662f6c8ull [H-THIN]
//   SameBarBatchM: digest 0x10604224255b732aull -> 0x5517e412f630d8c8ull [H-THIN]
//   CloseOrderAdds: digest 0xa7d126e01939e06dull -> 0xe5d547fd7ea6eb99ull [H-THIN]
//   CloseOrderAddsM: digest 0x72762eb6d5e1230cull -> 0x2fc90068db6aa341ull [H-THIN]
//   DelayedStops: digest 0xa655cdf979a2d473ull -> 0xf698a0012daa63b3ull [PAR-ORDERS-2, H-THIN]
//   DelayedStopsM: digest 0x1d34635f60c4dbdbull -> 0x046314c00141b54cull [PAR-ORDERS-2, H-THIN]
//   Storm01: digest 0x2940f65451a3189full -> 0x0d6f6de3707c0f23ull [H-THIN]
//   Storm01M: digest 0xbfc8780fbe24d51cull -> 0x17fdf11d7effc7f0ull [H-THIN]
//   Storm02: digest 0x951345d2c3fa83a0ull -> 0x5ab7e89bf0a32e17ull [PAR-ORDERS-2, H-THIN]
//   Storm02M: digest 0x1521264d78122ebeull -> 0xae05144418043f11ull [PAR-ORDERS-2, H-THIN]
//   Storm03: digest 0x25f90b9eeb5f057aull -> 0x1734fbc73a88fdafull [H-THIN]
//   Storm03M: digest 0xe4da66913719f57aull -> 0x87784b723c37ec66ull [H-THIN]
//   Storm04: digest 0x3157bd59f491a789ull -> 0x33ceb62ad976d38aull [H-THIN]
//   Storm04M: digest 0xa1dd548b8f00457eull -> 0xb06e7fe199931e4aull [H-THIN]
//   Storm05: digest 0x8eacccdcac89765cull -> 0x00106a73f4035d2bull [PAR-ORDERS-2, H-THIN]
//   Storm05M: digest 0x67d9decf4dd40cb4ull -> 0xdef761ffd71cac33ull [PAR-ORDERS-2, H-THIN]
//   Storm06: digest 0x4053ebf00e230b53ull -> 0x6bfcdec22c1a1c8full [H-THIN]
//   Storm06M: digest 0x4d4c9f8c75e1901bull -> 0x44fe7480122bc682ull [H-THIN]
//   Storm07: digest 0xf7e280a190e60133ull -> 0xacff98851a92d473ull [H-THIN]
//   Storm07M: digest 0x3b29ea97a5b2dd0aull -> 0x196a55d2091dc429ull [H-THIN]
//   Storm08: digest 0x9302e1c04c2dfedfull -> 0x03ba3cc50503307dull [PAR-ORDERS-2, H-THIN]
//   Storm08M: digest 0x8944facb400c0524ull -> 0xcdb1ebd3491998e5ull [PAR-ORDERS-2, H-THIN]
//   Storm09: digest 0x09195d4f14ec28ddull -> 0xc5746cc50cf41375ull [H-THIN]
//   Storm09M: digest 0x5a6cd7deec2033ffull -> 0x8aa89637b4d04cf0ull [H-THIN]
//   Storm10: digest 0x7ae3261a9cbdeff3ull -> 0x2697bb1c5389db54ull [PAR-ORDERS-2, H-THIN]
//   Storm10M: digest 0x03595faccb3309cdull -> 0x741a981667c1a302ull [PAR-ORDERS-2, H-THIN]
//   Storm11: digest 0xf46684d86365208aull -> 0x7cfb0ba740c2806bull [H-THIN]
//   Storm11M: digest 0xb5205907e08e01bfull -> 0xcfc4532d945da385ull [H-THIN]
//   Storm12: digest 0x8b151167a2310837ull -> 0x659852f60d3d358cull [PAR-ORDERS-2, H-THIN]
//   Storm12M: digest 0xc49a83bf5709682bull -> 0xdb3db1a969f1b59aull [PAR-ORDERS-2, H-THIN]
//   Storm13: digest 0xde3f322bf0c59a98ull -> 0xe613ff94ad1aad2aull [H-THIN]
//   Storm13M: digest 0xf7d902eba9385f60ull -> 0xf7793304d1dbd532ull [H-THIN]
//   Storm14: digest 0x1ac3a18ac2e4ed4bull -> 0x0b1595a2d45290f2ull [H-THIN]
//   Storm14M: digest 0xd88e046854060dd6ull -> 0x9e9a3044d9dbcad8ull [H-THIN]
//   Storm15: digest 0x6229ca73e971d1c1ull -> 0xc2912804f77858fbull [H-THIN]
//   Storm15M: digest 0xa648d45a63e9a8afull -> 0xf32358c4a29e8066ull [H-THIN]
//   Storm16: digest 0x8918c41ad3b998bdull -> 0x9f128f923d41d2e7ull [H-THIN]
//   Storm16M: digest 0x6b216cf99a1880dfull -> 0x72b90fec2e8871d7ull [H-THIN]
//   Storm17: digest 0x644e0ad8e5fd4833ull -> 0xd62326206a38e5f5ull [PAR-ORDERS-2, H-THIN]
//   Storm17M: digest 0x46e2d77c04f174e3ull -> 0x9631182cfd1c6023ull [PAR-ORDERS-2, H-THIN]
//   Storm18: digest 0xe7e874c21bf9c5fcull -> 0x86e8b0cc2cbda4aeull [PAR-ORDERS-2, H-THIN]
//   Storm18M: digest 0x75b39ccdb9b4542dull -> 0xd9fb27e46899ccd7ull [PAR-ORDERS-2, H-THIN]
//   Storm19: digest 0x8c49334fb012a382ull -> 0xe92413fbdc464242ull [PAR-ORDERS-2, H-THIN]
//   Storm19M: digest 0x83ea12d967fea7e7ull -> 0xa9a584e70d470321ull [PAR-ORDERS-2, H-THIN]
//   Storm20: digest 0xe93eebdfc01f57b4ull -> 0x93de366f51f2315dull [PAR-ORDERS-2, H-THIN]
//   Storm20M: digest 0xfdb5a657600e2375ull -> 0x201adc8ab4ea9bdbull [PAR-ORDERS-2, H-THIN]
//   Storm21: digest 0xc0aad15a28128003ull -> 0xd4a8eda3db34c6eeull [H-THIN]
//   Storm21M: digest 0xbc3fbaacf5272ad1ull -> 0xefaa36484eb9c7a1ull [H-THIN]
//   Storm22: digest 0xda5de455f464504dull -> 0x686821a1adb13279ull [PAR-ORDERS-2, H-THIN]
//   Storm22M: digest 0xfdaa191a97b50614ull -> 0x28a2c0fefdac67afull [PAR-ORDERS-2, H-THIN]
//   Storm23: digest 0xb91e295d6da6778cull -> 0xfac7dcb54dc93113ull [PAR-ORDERS-2, H-THIN]
//   Storm23M: digest 0x78f7d0134456384full -> 0xe66e15ba3a360e59ull [PAR-ORDERS-2, H-THIN]
//   Storm24: digest 0x6f40ccb0266ca278ull -> 0x9a05f4cc2a37c8b8ull [H-THIN]
//   Storm24M: digest 0xa2eeb9f1d0e10619ull -> 0xa1f1acfcca37ef51ull [H-THIN]
//   Legs01: digest 0xb34653b540b649dfull -> 0x2257c1f1b017aff6ull [H-THIN]
//   Legs01M: digest 0xafbbc030265c824full -> 0xdeeb42cf30042b94ull [H-THIN]
//   LegsStops01: digest 0x622c768899d0febaull -> 0xe82893532dd3da24ull [H-THIN]
//   LegsStops01M: digest 0xd71b800ba07f1670ull -> 0x40cde458e42af83dull [H-THIN]
//   Legs02: digest 0xe6cecd70ee4e816cull -> 0x290854a540c0effdull [H-THIN]
//   Legs02M: digest 0x9932159d4daf8f18ull -> 0xa31bffc389143eaaull [H-THIN]
//   LegsStops02: digest 0x032c556130d84ee8ull -> 0x7aa8ab78f1f5ada3ull [H-THIN]
//   LegsStops02M: digest 0xb2d41090d3afed86ull -> 0xa1d4657aea1b015dull [H-THIN]
//   Legs03: digest 0xe484f43d3f03e46aull -> 0x4a813820bb3a558dull [H-THIN]
//   Legs03M: digest 0x5a7256077ac9caf7ull -> 0xc10d45c7cb3cbee5ull [H-THIN]
//   LegsStops03: digest 0xd1cb8cd8c6459831ull -> 0xc02aaa3f7c355e7aull [H-THIN]
//   LegsStops03M: digest 0x6f87644ed30f1f84ull -> 0x55a7fe1ea0fc100aull [H-THIN]
//   Legs04: digest 0x9405751b42b03526ull -> 0x254b1a89ea0388ddull [H-THIN]
//   Legs04M: digest 0xf80fabe52a3a310bull -> 0x079706336deb5323ull [H-THIN]
//   LegsStops04: digest 0x3b9823513ae000abull -> 0xc6a5620646c92b3cull [H-THIN]
//   LegsStops04M: digest 0x939d11e8a52ef4a6ull -> 0xbcad7c107485fbe8ull [H-THIN]
//   Legs05: digest 0xbe440458b5a03c6bull -> 0x2b3d7db72415c3ecull [H-THIN]
//   Legs05M: digest 0xab877ee06eeef9deull -> 0x88fd0678c5020748ull [H-THIN]
//   LegsStops05: digest 0x9dd37a12391bd5f1ull -> 0x94435fe6bea6a39dull [H-THIN]
//   LegsStops05M: digest 0x5895c3b5e20f05d2ull -> 0x2722fdb103c71c42ull [H-THIN]
//   Legs06: digest 0x8273cddc66300d47ull -> 0x6e7d43e693bec002ull [H-THIN]
//   Legs06M: digest 0x38b98f46b0793f2cull -> 0x2fc1828cff3085f2ull [H-THIN]
//   LegsStops06: digest 0x5eafd9de638208b3ull -> 0x198f7d7e224884c0ull [H-THIN]
//   LegsStops06M: digest 0x06d7e046fb01bdf4ull -> 0x507c89b50b4d4b2bull [H-THIN]
//   TwoEntries: digest 0x8c5be2d95d0be7e5ull -> 0x06f2ecb7c1a3a480ull [H-THIN]
//   TwoEntriesM: digest 0xfbbd9f232e1ccfbcull -> 0x7c956e01ced10ccbull [H-THIN]
//   PyramidLots: digest 0x196e1c6f6d80b3feull -> 0x243689d4eeaf8d3bull [H-THIN]
//   PyramidLotsM: digest 0xc771a9a6a70374c6ull -> 0x7c425d1716c9a5a2ull [H-THIN]
//   LegBesideClose: digest 0x805b56fa470a4dbeull -> 0xfd494f8d3e8228d4ull [H-THIN]
//   LegBesideCloseM: digest 0x8e0bb72d36ce8063ull -> 0x4a9e3df3ac353419ull [H-THIN]
//   TwoLegsOnly: digest 0x0ed47ce9f98c045aull -> 0x1e97c755ea7f6e5full [H-THIN]
//   TwoLegsOnlyM: digest 0xa713e15d8063372full -> 0x8b4283e07b576d5full [H-THIN]
//   LegsApart: digest 0xcfcd1f1d87803a44ull -> 0x64ff417b6bcf212full [H-THIN]
//   LegsApartM: digest 0x701aca7df9071fb5ull -> 0xaa0c742ddeacc4d5ull [H-THIN]
// expectation corrected (fill recalculation integration v19 hash correction, 1 values over 1 rows), because the integrated tree's picks move v19 hash values inside the unreleased epoch: fill recalculation corrections' recalculation rules (findings 1-2, an exit placed on a fill at a bar's extreme reads that fill; finding 4, after the matcher's own-level fill on a bar's first extreme the recalculation's orders act from that extreme); old values are the integrated source rules' pins, which every fill recalculation integration commit before the order recalculation correction kept (0631e045 reproduces each), harvested with this TU's own switch on the integrated tree and at every order recalculation commit; the source folds, closed trades and recorded rows did not move:
//   ConfigFlags103: digest 0x9e412b4fb357ae55ull -> 0x275174bdfd481a1bull [PAR-ORDERS-3 f1-2, PAR-ORDERS-3 f4]
// Integrated order and margin rules re-harvested it once on the integrated tree (main 962960b3 and the
// wave-J picks) with PINEFORGE_D2D_PUBLICATION_HARVEST; the same harvest
// against main reproduces every old row. 142 of 156 runs move, each
// marked with the pick(s) at whose boundary it moved (a harvest at every
// pick); an instrumented copy of the adapter (scratch only) shows that
// pick's rule firing in the run on the final tree, or, marked superseded,
// at the boundary before the named later pick and not after it:
//   Config01: digest 0xb668af594ea2f5d9 -> 0x2338d6688ca58837 [W3B F02 first id; W3B void exit]
//   ConfigFlags101: digest 0xe7f27c137f45ac4b -> 0x6b3262a158c0e86d [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config01M: digest 0x1efcbeef8aa1dc6d -> 0x8b63a249e4bcbf1f [W3B void exit]
//   ConfigFlags101M: digest 0xbee912e49e616f4e -> 0xae3b2b9fc4e23750 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config02: digest 0x341cf20ba6b96fc3 -> 0x9fc3f24e211e1726, trades 11 -> 10 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R-A]
//   ConfigFlags102: digest 0xef9792602fc551c1 -> 0x443b33f233df5591, trades 52 -> 49 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config02M: digest 0x4983b8719bbfd192 -> 0x8cddc71b29406412, trades 11 -> 10 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R-A]
//   ConfigFlags102M: digest 0xeed018756d1228e9 -> 0x000ba0de0f306cb9, trades 52 -> 49 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config03: digest 0x0fc93105580e996e -> 0xc5424169be207aa2, trades 48 -> 53 [W3B F02 first id; W3B void exit; W8A R-B]
//   ConfigFlags103: digest 0x275174bdfd481a1b -> 0x70b81ca88d79dcc3, folds 184 -> 182, trades 63 -> 61 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W5 MK; W4 F19c; R1-CONSOLIDATE R1]
//   Config03M: digest 0x2e2ff1ccdf841c8d -> 0xea3de174c93cccc5, trades 44 -> 49 [W3B F02 first id; W3B void exit; W8A R-B]
//   ConfigFlags103M: digest 0xa68e0a951db111dd -> 0x8f0124d4ee2a443c, folds 184 -> 182, trades 65 -> 63 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W5 MK; R1-CONSOLIDATE R1]
//   Config04: digest 0x63aa9da27d89b846 -> 0x5fc85948d1cc71eb [W3B F02 ledger booking; W3B void exit]
//   ConfigFlags104: digest 0xefbb1c6bfcb31f17 -> 0x97b7894a32af23f1, trades 13 -> 14 [W3B F02 first id; W3B void exit; W8A R-B]
//   Config04M: digest 0xba3069b5b515a320 -> 0x87cc9f67ed62f28e [W3B F02 ledger booking; W3B void exit]
//   ConfigFlags104M: digest 0x0b1d2d1d8096f6b9 -> 0x3850e6440128d893, trades 13 -> 14 [W3B F02 first id; W3B void exit; W8A R-B]
//   Config05: digest 0x705de70e2d70af67 -> 0x85c421ae2f21507f, trades 14 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   ConfigFlags105: digest 0x69dac2f5ec1d400c -> 0xa103dd79855f049c, trades 13 -> 12 [W3B F02 ledger booking; W3B void exit]
//   Config05M: digest 0x7f5b8acc384eb6da -> 0x8422d41a3aa8dee1, trades 14 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   ConfigFlags105M: digest 0x3e23588769a2f97b -> 0x43e37c3b91360e9a, trades 13 -> 12 [W3B F02 ledger booking; W3B void exit]
//   Config06: digest 0x9f061ce6918f93c5 -> 0xd365aa9c3705ae1f [W3B void exit]
//   ConfigFlags106: digest 0xb5e0aaa404ca93b3 -> 0x4fc0738f0271278c [W3B void exit; W5 C1; W4 F08]
//   Config06M: digest 0x1ef42058337147b8 -> 0x21e19f868e2ac1a1 [W3B void exit]
//   ConfigFlags106M: digest 0x3f82500e8ed30156 -> 0x83a9bde980d36054 [W3B void exit; W5 C1; W4 F08]
//   Config07: digest 0x86c366bc672888fa -> 0xa2e64f9925787e69 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags107: digest 0xbe9ea2687b1b417a -> 0xabda13a612cf944d, trades 20 -> 22 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Config07M: digest 0x0bdf3ca651b69092 -> 0x9a4813d5ba021f90 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags107M: digest 0x2a5b0d3d56b2cd03 -> 0xca421b83f6380179, trades 21 -> 23 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Config08: digest 0xa23953fc578a6b43 -> 0xde6e8977d6fccc6f [W3B void exit]
//   ConfigFlags108: digest 0x10e8434816e387af -> 0xe78d704b74e4f695 [W3B void exit; W4 F08]
//   Config08M: digest 0x1f60bb9c965465d8 -> 0xe9dabaa4abe5ce0d [W3B void exit]
//   ConfigFlags108M: digest 0x2271fc69af564e4c -> 0x75aac168f00f1801 [W3B void exit; W4 F08]
//   Config09: digest 0x9360d69c97c9db7b -> 0xe6ce749e6d011633 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags109: digest 0x30a8c80d3bd0ad61 -> 0x18457ecdd3b9059b, trades 42 -> 45 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8A R-B]
//   Config09M: digest 0x9e5b912398d35af8 -> 0xcad60c482f2dadb6 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags109M: digest 0x5a3876b995a66c76 -> 0xb8b2405ade532a1a, trades 42 -> 45 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8A R-B]
//   Config10: digest 0x18f9e53074280722 -> 0x89d9ee8fcfdb8d2b [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags110: digest 0x248ead6c9dbf66b7 -> 0xfd01004606da1f60, trades 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Config10M: digest 0x4be74baf8fc46644 -> 0x27b4e0d84ceb64c8 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags110M: digest 0x54a9f81cdce9d069 -> 0xff6fa6e9e28a9bdf, trades 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Config11: digest 0xb150c52332d168ff -> 0xb20c8cbfea616264 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags111: digest 0x32f4fb6b779cc554 -> 0xcc9cdc745a08b222, trades 19 -> 17 [W3B F02 first id; W3B void exit; W4 F08]
//   Config11M: digest 0xc8005b52c87cf782 -> 0x3c15e549c4ca8b3b [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags111M: digest 0xdb5300166665f9c1 -> 0xbb8e81d92e1268bc, trades 19 -> 17 [W3B F02 first id; W3B void exit; W4 F08]
//   Config12: digest 0xc51092de174909d7 -> 0x8f89d528e22725e5 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags112: digest 0x68af9f1a740c44e9 -> 0xeffa667f3295fb5d, trades 18 -> 19 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1]
//   Config12M: digest 0x3edbdba7792b3233 -> 0x7628205f68612a98 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags112M: digest 0xfd4565803d79a56b -> 0x16a09b30a0769034, trades 18 -> 19 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1]
//   Config13: digest 0x254b2221a515f9e7 -> 0x4404022d43781ea0 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags113: digest 0x6c6163d6eb022517 -> 0xbd64633fe83e7319 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config13M: digest 0x2e78fa9fbc049ded -> 0x2ae2c70980ac0fd2 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags113M: digest 0x6e9f5a9ece8a9c58 -> 0xeb38b6811f6a8bbf [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Config14: digest 0x523695406e13e23c -> 0xa3f9a925e91a4f7c [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags114: digest 0x65aeb7fa3c3ab6bf -> 0xb481578151a6b65b, trades 60 -> 66 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W4 MCSIZE; W8A R3; R1-CONSOLIDATE R1]
//   Config14M: digest 0x9a3809499b3623c6 -> 0x5289594882c86a97 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags114M: digest 0x63e140a82186a98d -> 0xe22c1fc0d8f6feea, trades 60 -> 66 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W4 MCSIZE; W8A R3; R1-CONSOLIDATE R1]
//   Config15: digest 0xad1c7175dc94f6bc -> 0x186642fe4a546b57 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   ConfigFlags115: digest 0x0141076a069b89e3 -> 0x2498f0b2c19691b0 [W3B void exit]
//   Config15M: digest 0x1344d28fa92876b9 -> 0xf26e418f92af8c2a [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   ConfigFlags115M: digest 0xd8441700cc46211d -> 0xf689ea3140af17e6 [W3B void exit]
//   Config16: digest 0x2533d8cb0bd677c4 -> 0x40c001863790e4bb [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags116: digest 0xf6100c192c1b1a47 -> 0x6ea5c86901105686, trades 19 -> 21 [W3B F02 first id; W3B void exit; W8A R-B]
//   Config16M: digest 0xfff00bd45398ff09 -> 0x06b36e850ad09548 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   ConfigFlags116M: digest 0x4e9b7658af4a3968 -> 0xf4f9194225b2a7af, trades 19 -> 21 [W3B F02 first id; W3B void exit; W8A R-B]
//   CloseAllThenEntry: digest 0xc9a6feca41e82e29 -> 0x279fa9da8fb40549 [W3B F02 first id]
//   CloseAllThenEntryM: digest 0xd0aa4f83cfd909c6 -> 0xc6baa19d8a587d60 [W3B F02 first id]
//   SameBarBatch: digest 0x67372c2ba662f6c8 -> 0x167ef4263f9ae286 [W3B F02 first id; W3B F02 ledger booking]
//   SameBarBatchM: digest 0x5517e412f630d8c8 -> 0x488225822bf669d0 [W3B F02 first id; W3B F02 ledger booking]
//   CloseOrderAdds: digest 0xe5d547fd7ea6eb99 -> 0x1b5718bfccc88d5b [W3B F02 ledger booking]
//   CloseOrderAddsM: digest 0x2fc90068db6aa341 -> 0xbab50be39f3d0b28 [W3B F02 ledger booking]
//   DelayedStops: digest 0xf698a0012daa63b3 -> 0x43bed101b5c70825 [W3B F02 first id; W8D]
//   DelayedStopsM: digest 0x046314c00141b54c -> 0xeebabaa7a380fb84 [W3B F02 first id]
//   Storm01: digest 0x0d6f6de3707c0f23 -> 0x4fcc1a18f96048be [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm01M: digest 0x17fdf11d7effc7f0 -> 0x00cdd69222a72577 [W3B F02 first id; W3B void exit]
//   Storm02: digest 0x5ab7e89bf0a32e17 -> 0xc147c03e2f6038fe [W3B void exit; W4 F19c]
//   Storm02M: digest 0xae05144418043f11 -> 0x745faf07c1b57317 [W3B void exit]
//   Storm03: digest 0x1734fbc73a88fdaf -> 0x662d5ebe04f3918f [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm03M: digest 0x87784b723c37ec66 -> 0x4b0d6e52556ad140 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm04: digest 0x33ceb62ad976d38a -> 0x07c17443f491fb30, trades 22 -> 24 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm04M: digest 0xb06e7fe199931e4a -> 0x74d239698dac5c24, trades 22 -> 24 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm05: digest 0x00106a73f4035d2b -> 0x8c67fec9d289937d, folds 81 -> 80 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F19c]
//   Storm05M: digest 0xdef761ffd71cac33 -> 0xfbdf760609e41925, trades 17 -> 18 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm06: digest 0x6bfcdec22c1a1c8f -> 0x64b975d6442847b8, trades 11 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm06M: digest 0x44fe7480122bc682 -> 0x7c34e84d996f62b1, trades 11 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm07: digest 0xacff98851a92d473 -> 0x8c50963e152ddba8 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm07M: digest 0x196a55d2091dc429 -> 0xa75412c0c52f6ac1 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm08: digest 0x03ba3cc50503307d -> 0x3c2a5b9c43c4fd89 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm08M: digest 0xcdb1ebd3491998e5 -> 0x7bfabcd35099442c [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm09: digest 0xc5746cc50cf41375 -> 0x8087e1c554317200, trades 21 -> 23 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm09M: digest 0x8aa89637b4d04cf0 -> 0x31d4f5fc5411c31f, trades 20 -> 22 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm10: digest 0x2697bb1c5389db54 -> 0xf7007d9d5ea3296e, folds 65 -> 63, trades 16 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm10M: digest 0x741a981667c1a302 -> 0x862537a926bed30e, folds 66 -> 64, trades 16 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm11: digest 0x7cfb0ba740c2806b -> 0x0780237b158be286, trades 22 -> 23 [W3B void exit; W4 F08]
//   Storm11M: digest 0xcfc4532d945da385 -> 0x1932b3271b2aaaba, trades 22 -> 23 [W3B void exit; W4 F08]
//   Storm12: digest 0x659852f60d3d358c -> 0x2f7a3a3d3b832e58, folds 86 -> 85, trades 20 -> 19 [W3B F02 first id; W3B F02 ledger booking, superseded by R1-CONSOLIDATE R1; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Storm12M: digest 0xdb3db1a969f1b59a -> 0x6a900d649bc55ad8, folds 86 -> 85, trades 20 -> 19 [W3B F02 first id; W3B F02 ledger booking, superseded by R1-CONSOLIDATE R1; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Storm13: digest 0xe613ff94ad1aad2a -> 0x97f4432edb19a7e9, trades 23 -> 25 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm13M: digest 0xf7793304d1dbd532 -> 0x1170d6964f4f90ea, trades 23 -> 25 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm14: digest 0x0b1595a2d45290f2 -> 0x5ac38849fb40f365, trades 18 -> 17 [W3B void exit; W4 F08]
//   Storm14M: digest 0x9e9a3044d9dbcad8 -> 0xc90b1227bf0f3b60, trades 18 -> 17 [W3B void exit; W4 F08]
//   Storm15: digest 0xc2912804f77858fb -> 0x86667ae71fa7953d [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm15M: digest 0xf32358c4a29e8066 -> 0x1d30c61ffbbb4270 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm16: digest 0x9f128f923d41d2e7 -> 0x73e4d05238964e31 [W3B void exit; W4 F08]
//   Storm16M: digest 0x72b90fec2e8871d7 -> 0x7e4c9a223abf773e [W3B void exit; W4 F08]
//   Storm17: digest 0xd62326206a38e5f5 -> 0xfdfa329cd436bbf9, folds 86 -> 83, trades 23 -> 21 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Storm17M: digest 0x9631182cfd1c6023 -> 0x535fe23b5fbfb5ea, folds 80 -> 78, trades 18 -> 17 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Storm18: digest 0x86e8b0cc2cbda4ae -> 0xf12b91d86413533c, folds 80 -> 79, trades 23 -> 22 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Storm18M: digest 0xd9fb27e46899ccd7 -> 0x979b7bbd26c38a56, folds 80 -> 79, trades 23 -> 22 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Storm19: digest 0xe92413fbdc464242 -> 0x2be2f691db8da9c4, folds 86 -> 81, trades 23 -> 20 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8E C1]
//   Storm19M: digest 0xa9a584e70d470321 -> 0x937badd205890225, folds 86 -> 82, trades 23 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8E C1]
//   Storm20: digest 0x93de366f51f2315d -> 0x604f8dc86a777322, folds 45 -> 43, trades 12 -> 10 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm20M: digest 0x201adc8ab4ea9bdb -> 0x08c037a58815f21e, folds 45 -> 43, trades 12 -> 10 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm21: digest 0xd4a8eda3db34c6ee -> 0xc35dd2c653db38ec [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm21M: digest 0xefaa36484eb9c7a1 -> 0xf770bc84f8b963b1 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Storm22: digest 0x686821a1adb13279 -> 0x6862e0fd009c1790 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm22M: digest 0x28a2c0fefdac67af -> 0xbf55a11e282da39f [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Storm23: digest 0xfac7dcb54dc93113 -> 0xb57c9d2a9d2d519f, folds 89 -> 87, trades 26 -> 28 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W4 F19c]
//   Storm23M: digest 0xe66e15ba3a360e59 -> 0x6b9e5e8f5194fdfb, folds 89 -> 87, trades 26 -> 28 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Storm24: digest 0x9a05f4cc2a37c8b8 -> 0x63f5f7e8631c6674 [W3B void exit]
//   Storm24M: digest 0xa1f1acfcca37ef51 -> 0x8ec5900090e03ba1 [W3B void exit]
//   LegsStops01: digest 0xe82893532dd3da24 -> 0xcce81db4d82a5c84 [W3B F02 ledger booking]
//   LegsStops01M: digest 0x40cde458e42af83d -> 0x26925b94c1b0b053 [W3B F02 ledger booking]
//   LegsStops02: digest 0x7aa8ab78f1f5ada3 -> 0xf8a76370e77c0288 [W3B F02 ledger booking]
//   LegsStops02M: digest 0xa1d4657aea1b015d -> 0x249639bbcf988992 [W3B F02 ledger booking]
//   Legs03: digest 0x4a813820bb3a558d -> 0xcc33c2bf5b9e3eb3 [W3B F02 ledger booking]
//   Legs03M: digest 0xc10d45c7cb3cbee5 -> 0xbb57583c687ffd41 [W3B F02 ledger booking]
//   LegsStops03: digest 0xc02aaa3f7c355e7a -> 0x6bfd3259a98f9a50 [W3B F02 ledger booking]
//   LegsStops03M: digest 0x55a7fe1ea0fc100a -> 0x649fef9865386a15 [W3B F02 ledger booking]
//   Legs04: digest 0x254b1a89ea0388dd -> 0x8fa244580a1b5d71 [W3B F02 ledger booking]
//   Legs04M: digest 0x079706336deb5323 -> 0xa9104fae5877598d [W3B F02 ledger booking]
//   LegsStops04: digest 0xc6a5620646c92b3c -> 0xd0b576fc1ba1e92a [W3B F02 ledger booking]
//   LegsStops04M: digest 0xbcad7c107485fbe8 -> 0x905b7c095270f8b8 [W3B F02 ledger booking]
//   LegsStops05: digest 0x94435fe6bea6a39d -> 0x7ee3974eb7d07a1e [W3B F02 ledger booking]
//   LegsStops05M: digest 0x2722fdb103c71c42 -> 0xf5c4797f33609847 [W3B F02 ledger booking]
//   LegsStops06: digest 0x198f7d7e224884c0 -> 0x0015322d33dc00be [W3B F02 ledger booking]
//   LegsStops06M: digest 0x507c89b50b4d4b2b -> 0x3014ef9c76c328ad [W3B F02 ledger booking]
//   TwoEntries: digest 0x06f2ecb7c1a3a480 -> 0xef5e45463539ecb2 [W3B F02 first id]
//   TwoEntriesM: digest 0x7c956e01ced10ccb -> 0xa5293744ba522c82 [W3B F02 first id]
//   LegBesideClose: digest 0xfd494f8d3e8228d4 -> 0x1559b022773e0bae [W3B F02 ledger booking]
//   LegBesideCloseM: digest 0x4a9e3df3ac353419 -> 0x2b0bb872ebf141d2 [W3B F02 ledger booking]
//   LegsApart: digest 0x64ff417b6bcf212f -> 0xaef3fc2d3d2e942d [W3B F02 ledger booking]
//   LegsApartM: digest 0xaa0c742ddeacc4d5 -> 0x650d1b75fc17cdb7 [W3B F02 ledger booking]
// Admission and margin corrections re-harvested it once on the integrated tree (integrated order and margin rules 4efcb8c5 and
// Admission and margin corrections' ten commits) with PINEFORGE_D2D_PUBLICATION_HARVEST; the same harvest against
// Integrated order and margin rules reproduces every old row. 27 of 156 runs move, each marked with the
// commit(s) at whose boundary it moved (a harvest at every commit): only the
// picked W5B-ENG-MARGIN-RESIDUAL rules SB and PC move any; CA, PA, SZ, FU,
// MS, SS, OU and OF move none. The rules are TradingView's (their lanes'
// tests/fixtures tapes):
//   ConfigFlags103: digest 0x70b81ca88d79dcc3ull -> 0xc2c52ca326f4f6d0ull, trades 61 -> 62 [W5B PC]
//   ConfigFlags105: digest 0xa103dd79855f049cull -> 0xebd79e5a335d3276ull [W5B PC]
//   ConfigFlags105M: digest 0x43e37c3b91360e9aull -> 0x5f5ee5744f67b56cull [W5B PC]
//   Config10: digest 0x89d9ee8fcfdb8d2bull -> 0x0a435dc90aec3bf9ull, trades 18 -> 17 [W5B SB]
//   Config10M: digest 0x27b4e0d84ceb64c8ull -> 0xa7b6beecb9aa3a97ull, trades 18 -> 17 [W5B SB]
//   ConfigFlags114: digest 0xb481578151a6b65bull -> 0x1cd02a838db42d9bull [W5B PC]
//   CloseOrderAdds: digest 0x1b5718bfccc88d5bull -> 0x88f567d058671ddfull [W5B PC]
//   CloseOrderAddsM: digest 0xbab50be39f3d0b28ull -> 0x3d5a1b4dc5db78baull [W5B PC]
//   Storm01M: digest 0x00cdd69222a72577ull -> 0x3dc7eab655ecce11ull, trades 14 -> 13 [W5B SB]
//   Storm03: digest 0x662d5ebe04f3918full -> 0x689afea66e651a47ull [W5B PC]
//   Storm03M: digest 0x4b0d6e52556ad140ull -> 0xc93ba02279910560ull [W5B PC]
//   Storm06: digest 0x64b975d6442847b8ull -> 0x6c7841c84c9be251ull [W5B PC]
//   Storm06M: digest 0x7c34e84d996f62b1ull -> 0x2d5832871b33599cull [W5B PC]
//   Storm09: digest 0x8087e1c554317200ull -> 0xf36667634a185ebdull [W5B PC]
//   Storm09M: digest 0x31d4f5fc5411c31full -> 0xce00b799a8f5fce2ull [W5B PC]
//   Storm11: digest 0x0780237b158be286ull -> 0xbaf0b6cf451e3aa8ull [W5B PC]
//   Storm11M: digest 0x1932b3271b2aaabaull -> 0x67cb9e94d9a557faull [W5B PC]
//   Storm14: digest 0x5ac38849fb40f365ull -> 0x774e0adda81bef05ull [W5B PC]
//   Storm14M: digest 0xc90b1227bf0f3b60ull -> 0xdddcaf20cc1357c0ull [W5B PC]
//   Storm15M: digest 0x1d30c61ffbbb4270ull -> 0xec2886ecd5bbd6fdull, trades 14 -> 13 [W5B SB]
//   Storm16: digest 0x73e4d05238964e31ull -> 0x22efc7988df63201ull [W5B PC]
//   Storm16M: digest 0x7e4c9a223abf773eull -> 0x3a4c9fb2446c31c7ull [W5B PC]
//   Storm17: digest 0xfdfa329cd436bbf9ull -> 0x882383bc431065adull [W5B SB]
//   Storm17M: digest 0x535fe23b5fbfb5eaull -> 0xee2c56f66947ceacull [W5B SB]
//   Storm20: digest 0x604f8dc86a777322ull -> 0x411a4fdcd5c11299ull, folds 43 -> 44, trades 10 -> 11 [W5B PC]
//   Storm21: digest 0xc35dd2c653db38ecull -> 0xf7b8d2e1e5dbff53ull [W5B PC]
//   Storm21M: digest 0xf770bc84f8b963b1ull -> 0x261cd4c819b89bccull [W5B PC]
// Later order and timing integration re-harvested it once on the integrated tree (main 74491fa1, with
// ten diagnostic commits, eleven time and color commits, and the integration's own
// three commits, lane W12-ENG-TIME's thirteen and lane W13-ENG-MARGIN-OPP's
// four) with PINEFORGE_D2D_PUBLICATION_HARVEST; the same harvest against main
// reproduces every old row. One run moves, and a harvest at each side of the
// W13 CP pick places it there: the tree just before it reproduces main's row,
// the tree at it already has the head's -- the value lane W13 harvested on its
// own tree. Config03 calls its whole short at a bar's close, where the path
// after the fill is adverse only at that close; the call is now taken there
// after the script, which reads the short and places its strategy.close_all(),
// and the flat purge retires that order once the call empties the book. The
// closed trades and every count keep their values; the digest takes in the
// placed and retired order:
//   Config03: digest 0xc5424169be207aa2ull -> 0xdf3025153dce2e2bull [W13 CP]
// Lane TAIL-D re-harvested it once on its tree (8988faff and the lane's ten
// rule commits) with PINEFORGE_D2D_PUBLICATION_HARVEST; the same harvest
// against 8988faff reproduces every old row. 4 of 156 runs move, digest only
// (every trade and count unchanged), and a harvest after each rule commit
// places all four at FP17 (an exit limit the recalculation of an entry's open
// fill places at or through the open print fills there,
// tests/fixtures/coof_open_limit):
//   Storm02: digest 0xc147c03e2f6038feull -> 0x425da535d3f7f803ull [TAIL-D FP17]
//   Storm05: digest 0x8c67fec9d289937dull -> 0x15759d5d500e7b69ull [TAIL-D FP17]
//   Storm19: digest 0x2be2f691db8da9c4ull -> 0x1141e20bcecc13caull [TAIL-D FP17]
//   Storm23: digest 0xb57c9d2a9d2d519full -> 0x613145193da5fe25ull [TAIL-D FP17]
// Fill and close-pass corrections re-harvested it once on its tree (the exit correction's
// rule applied to order and timing integration 8988faff, then the six fill and close rules) with
// PINEFORGE_D2D_PUBLICATION_HARVEST; the same harvest against 8988faff
// reproduces every old row. 4 of 156 runs move, each marked with the commit at
// whose boundary it moved (a harvest at every commit); their closed trades and
// every count keep their values (W2 = the refill after a fill forced onto a
// leg's end, OPEN = the exit stop born through by a later open fill, POOC =
// the close pass's priced adds):
//   ConfigFlags103: digest 0xc2c52ca326f4f6d0ull -> 0x405c89f8d0c4f0a8ull [TAIL-C OPEN]
//   Storm08: digest 0x3c2a5b9c43c4fd89ull -> 0x3fbbfd35e31f33f4ull [TAIL-C OPEN]
//   Storm12: digest 0x2f7a3a3d3b832e58ull -> 0x7530d5bfdf947e25ull [TAIL-C OPEN]
//   Storm22: digest 0x6862e0fd009c1790ull -> 0x699bd1943a7cf263ull [TAIL-C OPEN]
// Combined fill and margin integration harvested it once more on the integrated tree (engine main 7239ab37
// with lanes TAIL-A, TAIL-B, TAIL-G, TAIL-D, TAIL-H, TAIL-E and TAIL-C picked,
// in that order) and at each lane boundary of that history: main reproduces
// every old row, the 4 TAIL-D rows move at TAIL-D's picks and the 4 TAIL-C
// rows at TAIL-C's, each to its lane's value above; no other pick moves one.
// Ordinary opening-stop audit: Storm02 has long and short callbacks, slippage 0;
// Storm05 and Storm23 have short callbacks, slippage 0. The long Storm02 callback
// is outside the short-only coof_marketable_stop tapes; their short callbacks
// are margin-backed shapes, outside those margin-free tapes. Activation and
// Market conversion are narrowed accordingly; all six ordinary/magnified Storm
// digits remain at baseline. No publication expectation is refreshed.
// The global exit children change re-harvested it the same way on its tree (124 of 156 runs move), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4).
// With the three hash inputs taken out (the host-extension fold, the recorded
// broker-state hash rows, the final hash) this TU prints the same table against
// main 700c5d24 and this tree except Config16: its 18th trade, a named stop already
// through when its short limit entry fills, now fills at that fill plus one tick of
// slippage (107.75) instead of the level the bar crossed before the entry (105.5),
// as the stress shapes show. Every count
// is unchanged:
//   Config01: digest 0x2338d6688ca58837ull -> 0x31d2128500b8c810ull
//   ConfigFlags101: digest 0x6b3262a158c0e86dull -> 0x182b39aa6a8c8b09ull
//   Config01M: digest 0x8b63a249e4bcbf1full -> 0xda523bf6f1ff5da9ull
//   ConfigFlags101M: digest 0xae3b2b9fc4e23750ull -> 0x797804281338616eull
//   Config02: digest 0x9fc3f24e211e1726ull -> 0xa7c6dc31b184c062ull
//   ConfigFlags102: digest 0x443b33f233df5591ull -> 0x77c5d6a390151224ull
//   Config02M: digest 0x8cddc71b29406412ull -> 0xe56da321d367a98cull
//   ConfigFlags102M: digest 0x000ba0de0f306cb9ull -> 0x3ddbee2abb471b98ull
//   Config03: digest 0x8528140cf26cf73cull -> 0x08dc07e410fc80b9ull
//   ConfigFlags103: digest 0xc5c10186ccb406e9ull -> 0x98bd980334fb3389ull
//   Config03M: digest 0x01f7acf1f8c58dddull -> 0x5a61078d2cbfcc29ull
//   ConfigFlags103M: digest 0x1a1c983bde0e4d96ull -> 0x8159521b2ffa0ca2ull
//   Config04: digest 0x5fc85948d1cc71ebull -> 0x8f2f44270196ded6ull
//   ConfigFlags104: digest 0x97b7894a32af23f1ull -> 0xd01d770f131d65b7ull
//   Config04M: digest 0x87cc9f67ed62f28eull -> 0x3e8e13fda49449b8ull
//   ConfigFlags104M: digest 0x3850e6440128d893ull -> 0x43bc541d78c89e31ull
//   Config05: digest 0x85c421ae2f21507full -> 0x9d89db71dda55713ull
//   ConfigFlags105: digest 0xebd79e5a335d3276ull -> 0x9ca36cf70fbe46dfull
//   Config05M: digest 0x8422d41a3aa8dee1ull -> 0xc6ab3f6b28bc38beull
//   ConfigFlags105M: digest 0x5f5ee5744f67b56cull -> 0x7be4baad25309c76ull
//   Config06: digest 0xd365aa9c3705ae1full -> 0xc5c0924d42de3c09ull
//   ConfigFlags106: digest 0x4fc0738f0271278cull -> 0x61fbb144d4a4d992ull
//   Config06M: digest 0x21e19f868e2ac1a1ull -> 0x2d43d3b138cf9301ull
//   ConfigFlags106M: digest 0x83a9bde980d36054ull -> 0x743fe463843c0c27ull
//   Config07: digest 0xa2e64f9925787e69ull -> 0x674b81005f9768cfull
//   ConfigFlags107: digest 0xabda13a612cf944dull -> 0x1c2e8788412933f8ull
//   Config07M: digest 0x9a4813d5ba021f90ull -> 0x308f2486fa771f30ull
//   ConfigFlags107M: digest 0xca421b83f6380179ull -> 0xdd08094886a56aa1ull
//   Config08: digest 0xde6e8977d6fccc6full -> 0x74a00141ead9ff5bull
//   ConfigFlags108: digest 0xe78d704b74e4f695ull -> 0x69bc8df63a3dae4cull
//   Config08M: digest 0xe9dabaa4abe5ce0dull -> 0xb0841837b9745ddbull
//   ConfigFlags108M: digest 0x75aac168f00f1801ull -> 0x6e124ef876ee1eb7ull
//   Config09: digest 0xe6ce749e6d011633ull -> 0xbf4f528b905854c2ull
//   ConfigFlags109: digest 0x18457ecdd3b9059bull -> 0xbec8c2f2a1e3355bull
//   Config09M: digest 0xcad60c482f2dadb6ull -> 0x5b46dbc518eab274ull
//   ConfigFlags109M: digest 0xb8b2405ade532a1aull -> 0x949d1bee3fb2e2eaull
//   Config10: digest 0x0a435dc90aec3bf9ull -> 0xc19c68c60fab33eaull
//   ConfigFlags110: digest 0xfd01004606da1f60ull -> 0x5459b04e304fe3bcull
//   Config10M: digest 0xa7b6beecb9aa3a97ull -> 0x122baa54dbf2aeecull
//   ConfigFlags110M: digest 0xff6fa6e9e28a9bdfull -> 0x442b1334470df248ull
//   Config11: digest 0xb20c8cbfea616264ull -> 0x331bd85f32f8d029ull
//   ConfigFlags111: digest 0xcc9cdc745a08b222ull -> 0xd5244f565a53d0e7ull
//   Config11M: digest 0x3c15e549c4ca8b3bull -> 0x92f629637cecda50ull
//   ConfigFlags111M: digest 0xbb8e81d92e1268bcull -> 0xf6a424933c89f0d7ull
//   Config12: digest 0x8f89d528e22725e5ull -> 0xe38f7c1d9184919dull
//   ConfigFlags112: digest 0xeffa667f3295fb5dull -> 0xd35d36a03e4c76e3ull
//   Config12M: digest 0x7628205f68612a98ull -> 0x80e51eb102d48540ull
//   ConfigFlags112M: digest 0x16a09b30a0769034ull -> 0xea2bd7a7ab3457dfull
//   Config13: digest 0x4404022d43781ea0ull -> 0xb5e16162f8b1aacdull
//   ConfigFlags113: digest 0xbd64633fe83e7319ull -> 0x2d185d8da34d06ecull
//   Config13M: digest 0x2ae2c70980ac0fd2ull -> 0xdd48ef714c57ab37ull
//   ConfigFlags113M: digest 0xeb38b6811f6a8bbfull -> 0x641a157cadbd4246ull
//   Config14: digest 0xa3f9a925e91a4f7cull -> 0xac4e8d4393fc5c8eull
//   ConfigFlags114: digest 0x0e228ef5bd65a4e8ull -> 0x5ba816d3035e5910ull
//   Config14M: digest 0x5289594882c86a97ull -> 0x33aa7823f004513full
//   ConfigFlags114M: digest 0xec23dc5623bdcbd7ull -> 0x26ae2e662c9d6e78ull
//   Config15: digest 0x186642fe4a546b57ull -> 0x0de23720d948e602ull
//   ConfigFlags115: digest 0x2498f0b2c19691b0ull -> 0xef49d545aa0f75beull
//   Config15M: digest 0xf26e418f92af8c2aull -> 0x16d87fe364d379a1ull
//   ConfigFlags115M: digest 0xf689ea3140af17e6ull -> 0x4f867143b7e68019ull
//   Config16: digest 0x40c001863790e4bbull -> 0x12111f17f0631e40ull
//   ConfigFlags116: digest 0x6ea5c86901105686ull -> 0xf062830378fc647dull
//   Config16M: digest 0x06b36e850ad09548ull -> 0xa8d2819dd16d4c53ull
//   ConfigFlags116M: digest 0xf4f9194225b2a7afull -> 0x7d87a7333c612748ull
//   CloseAllThenEntry: digest 0x279fa9da8fb40549ull -> 0xa62c30d5de652cf0ull
//   CloseAllThenEntryM: digest 0xc6baa19d8a587d60ull -> 0xf1e300c1cbee3ebeull
//   Reversals: digest 0x23a3b43853bb2e1aull -> 0x71094a9d0a55d56bull
//   ReversalsM: digest 0x29160b951dc12d18ull -> 0x82cf4d57ffc988fbull
//   SameBarBatch: digest 0x167ef4263f9ae286ull -> 0xf5d9032f4adc5537ull
//   SameBarBatchM: digest 0x488225822bf669d0ull -> 0xef2267ffe47d784aull
//   CloseOrderAdds: digest 0x88f567d058671ddfull -> 0x71edee52fb9f0463ull
//   CloseOrderAddsM: digest 0x3d5a1b4dc5db78baull -> 0xe397d2974beb7820ull
//   DelayedStops: digest 0x43bed101b5c70825ull -> 0xaeb87857787eefa2ull
//   DelayedStopsM: digest 0xeebabaa7a380fb84ull -> 0xa5372b833b3b72bbull
//   Storm01: digest 0x4fcc1a18f96048beull -> 0x3262e4227877873full
//   Storm01M: digest 0x3dc7eab655ecce11ull -> 0x81394cb53836347full
//   Storm02: digest 0x425da535d3f7f803ull -> 0x67a916d5e5654ac9ull
//   Storm02M: digest 0x745faf07c1b57317ull -> 0xb1c4092731c1aff0ull
//   Storm03: digest 0x689afea66e651a47ull -> 0x3882198431226d3bull
//   Storm03M: digest 0xc93ba02279910560ull -> 0xe924c116ac2f7071ull
//   Storm04: digest 0x07c17443f491fb30ull -> 0x32ae091f217496f5ull
//   Storm04M: digest 0x74d239698dac5c24ull -> 0xd0e4d02cddd487b6ull
//   Storm05: digest 0x15759d5d500e7b69ull -> 0x77b51e46753e641cull
//   Storm05M: digest 0xfbdf760609e41925ull -> 0xfa8c7bc549eb7603ull
//   Storm06: digest 0x6c7841c84c9be251ull -> 0x08bcb70951b13623ull
//   Storm06M: digest 0x2d5832871b33599cull -> 0x35fc80c9ac1e84dbull
//   Storm07: digest 0x8c50963e152ddba8ull -> 0xd2db6c6ccc4cc8aeull
//   Storm07M: digest 0xa75412c0c52f6ac1ull -> 0xdd24736fb641419cull
//   Storm08: digest 0x3fbbfd35e31f33f4ull -> 0xe494e6047d8d3c34ull
//   Storm08M: digest 0x7bfabcd35099442cull -> 0x6de07fb9ae58e38eull
//   Storm09: digest 0xf36667634a185ebdull -> 0x8ef242d38861dfbdull
//   Storm09M: digest 0xce00b799a8f5fce2ull -> 0x5811362ad56e9947ull
//   Storm10: digest 0xf7007d9d5ea3296eull -> 0xcf25a075e8eef342ull
//   Storm10M: digest 0x862537a926bed30eull -> 0xbb27a7d5326e7a78ull
//   Storm11: digest 0xbaf0b6cf451e3aa8ull -> 0x48b4c85e44eec7a5ull
//   Storm11M: digest 0x67cb9e94d9a557faull -> 0x0f201229fac1e34dull
//   Storm12: digest 0x7530d5bfdf947e25ull -> 0x23dba443bd54a21bull
//   Storm12M: digest 0x6a900d649bc55ad8ull -> 0xb4a31c0afa9608a6ull
//   Storm13: digest 0x97f4432edb19a7e9ull -> 0xac17cc6af3536e5aull
//   Storm13M: digest 0x1170d6964f4f90eaull -> 0x7f2244d9967e2e6aull
//   Storm14: digest 0x774e0adda81bef05ull -> 0x881d26217cfff80dull
//   Storm14M: digest 0xdddcaf20cc1357c0ull -> 0xcff489d957517339ull
//   Storm15: digest 0x86667ae71fa7953dull -> 0xb328e1bd987feba1ull
//   Storm15M: digest 0xec2886ecd5bbd6fdull -> 0xf9c9756c338f6137ull
//   Storm16: digest 0x22efc7988df63201ull -> 0x77e2ccbbf316ed69ull
//   Storm16M: digest 0x3a4c9fb2446c31c7ull -> 0x149ce304657cb4beull
//   Storm17: digest 0x882383bc431065adull -> 0x5b185e3ee6e1536eull
//   Storm17M: digest 0xee2c56f66947ceacull -> 0xf8a5f5ebc1d0bbdbull
//   Storm18: digest 0xf12b91d86413533cull -> 0xca66435c9059f774ull
//   Storm18M: digest 0x979b7bbd26c38a56ull -> 0x39758f9c7c7b1b7eull
//   Storm19: digest 0x1141e20bcecc13caull -> 0x31665db6fec7e215ull
//   Storm19M: digest 0x937badd205890225ull -> 0xdb3d4be8a73d6a37ull
//   Storm20: digest 0x411a4fdcd5c11299ull -> 0x6553b52251409a50ull
//   Storm20M: digest 0x08c037a58815f21eull -> 0xa9eb81ea05cde681ull
//   Storm21: digest 0xf7b8d2e1e5dbff53ull -> 0x11106ad7d0d2096bull
//   Storm21M: digest 0x261cd4c819b89bccull -> 0xaea3f255e672f9baull
//   Storm22: digest 0x699bd1943a7cf263ull -> 0x8baa2f9d85197787ull
//   Storm22M: digest 0xbf55a11e282da39full -> 0x568459b941271e50ull
//   Storm23: digest 0x613145193da5fe25ull -> 0xbd87d9c4ab528ce8ull
//   Storm23M: digest 0x6b9e5e8f5194fdfbull -> 0xbaf875418c71afd6ull
//   Storm24: digest 0x63f5f7e8631c6674ull -> 0x556e0bf179e8561eull
//   Storm24M: digest 0x8ec5900090e03ba1ull -> 0xffa4d19d7e07cca7ull
//   TwoEntries: digest 0xef5e45463539ecb2ull -> 0x3c8710fd441285b6ull
//   TwoEntriesM: digest 0xa5293744ba522c82ull -> 0x02c530fc3ea1c8adull
// expectation corrected (G + L source money fold, 43 of 156 rows), because the source layer's fold (pineforge-source-adapter/v4) now folds the adapter's G + L source money (gains and losses, two realized-money accumulators) wherever their sum differs from the engine's running net profit; every closed trade is unchanged in every Trade field, as are the counts and net profits; harvested with this TU's own switch on the tree that adds the G + L money; the source folds, closed trades and recorded rows did not move:
//   Config01: digest 0x31d2128500b8c810ull -> 0xe752de2dd7010863ull
//   ConfigFlags101: digest 0x182b39aa6a8c8b09ull -> 0x19179db1a0eaed4dull
//   Config01M: digest 0xda523bf6f1ff5da9ull -> 0x3fac346cf0dfd611ull
//   ConfigFlags101M: digest 0x797804281338616eull -> 0x828c1a8486de7dbcull
//   ConfigFlags103: digest 0x98bd980334fb3389ull -> 0x3e57d9da83e37a90ull
//   ConfigFlags103M: digest 0x8159521b2ffa0ca2ull -> 0x093009bb7400f9e6ull
//   Config07: digest 0x674b81005f9768cfull -> 0xd9d3e307fbd37083ull
//   ConfigFlags107: digest 0x1c2e8788412933f8ull -> 0xa1c5304d09ed840full
//   Config07M: digest 0x308f2486fa771f30ull -> 0x39a5c46ca9dde53cull
//   ConfigFlags107M: digest 0xdd08094886a56aa1ull -> 0x309e017c2cec1d99ull
//   Config09: digest 0xbf4f528b905854c2ull -> 0x0e1130f27be90dc9ull
//   ConfigFlags109: digest 0xbec8c2f2a1e3355bull -> 0x5b094cce771a463dull
//   Config09M: digest 0x5b46dbc518eab274ull -> 0x8516eb5434e982c1ull
//   ConfigFlags109M: digest 0x949d1bee3fb2e2eaull -> 0xf5fedf3fd08d2537ull
//   Config10: digest 0xc19c68c60fab33eaull -> 0x3935ef7337848b09ull
//   Config10M: digest 0x122baa54dbf2aeecull -> 0x8c5b4dbb210ab0a4ull
//   Config11: digest 0x331bd85f32f8d029ull -> 0x20ebce3bc0c8f7e6ull
//   Config11M: digest 0x92f629637cecda50ull -> 0x081b828e33c83b35ull
//   Config14: digest 0xac4e8d4393fc5c8eull -> 0x0790948e51f47fe7ull
//   Config14M: digest 0x33aa7823f004513full -> 0xbe6ede6df7757dabull
//   Config15: digest 0x0de23720d948e602ull -> 0x50f4291e221846edull
//   Config15M: digest 0x16d87fe364d379a1ull -> 0x45c19d81b57dbc88ull
//   Config16: digest 0x12111f17f0631e40ull -> 0xa40dc13dfc6020daull
//   Config16M: digest 0xa8d2819dd16d4c53ull -> 0x77ab4693f93e9998ull
//   Storm04: digest 0x32ae091f217496f5ull -> 0x7fe213e69bacb416ull
//   Storm04M: digest 0xd0e4d02cddd487b6ull -> 0xcbf66004a097dd9aull
//   Storm05: digest 0x77b51e46753e641cull -> 0x2cbd035e654563adull
//   Storm05M: digest 0xfa8c7bc549eb7603ull -> 0x1d2d3cb30b645629ull
//   Storm06: digest 0x08bcb70951b13623ull -> 0x46fca021365eabbdull
//   Storm06M: digest 0x35fc80c9ac1e84dbull -> 0xdab2e58f2a967d63ull
//   Storm07: digest 0xd2db6c6ccc4cc8aeull -> 0xed87ebd53e8541faull
//   Storm07M: digest 0xdd24736fb641419cull -> 0x256345301bd94835ull
//   Storm09: digest 0x8ef242d38861dfbdull -> 0x5fa1c071ad028a37ull
//   Storm09M: digest 0x5811362ad56e9947ull -> 0x14a16ba1eb758cc5ull
//   Storm13: digest 0xac17cc6af3536e5aull -> 0x696fd99ab074a767ull
//   Storm13M: digest 0x7f2244d9967e2e6aull -> 0xc530a2795ae59349ull
//   Storm17: digest 0x5b185e3ee6e1536eull -> 0x0282eee14a50a3b2ull
//   Storm18: digest 0xca66435c9059f774ull -> 0x7f7d547d15124cbfull
//   Storm18M: digest 0x39758f9c7c7b1b7eull -> 0x2f28268b47beabafull
//   Storm20: digest 0x6553b52251409a50ull -> 0xc2e4766c4468e0d1ull
//   Storm20M: digest 0xa9eb81ea05cde681ull -> 0x50ef4cafe8ff7fbeull
//   Storm23: digest 0xbd87d9c4ab528ce8ull -> 0x3830c2ff0e888bdfull
//   Storm23M: digest 0xbaf875418c71afd6ull -> 0x7758f6756a947b75ull
// expectation corrected (admission and book rules fold, 41 of 156 rows), because the source layer's fold (pineforge-source-adapter/v4) now folds the admission and book rules' new state -- the close-first fact, a refused reversal's mark, the pyramiding records and the exit tombstones, each only while set; every closed trade is unchanged in every Trade field against the engine before this change (the per-trade %.17g dump of every run-pass and the no-hash digests), as are the counts; harvested with this TU's own switch; the source folds, closed trades and recorded rows did not move:
//   Config03: digest 0x08dc07e410fc80b9ull -> 0x293c86957411946bull
//   ConfigFlags103: digest 0x3e57d9da83e37a90ull -> 0x8d55c22cdbe324aaull
//   Config03M: digest 0x5a61078d2cbfcc29ull -> 0xb65d642e8c865af1ull
//   ConfigFlags103M: digest 0x093009bb7400f9e6ull -> 0xc9cdec59ae965800ull
//   ConfigFlags104: digest 0xd01d770f131d65b7ull -> 0x1477eaaef76fa4e5ull
//   ConfigFlags104M: digest 0x43bc541d78c89e31ull -> 0x05a9ecb81182f743ull
//   ConfigFlags105: digest 0x9ca36cf70fbe46dfull -> 0xcd5f5482e46a73d6ull
//   ConfigFlags105M: digest 0x7be4baad25309c76ull -> 0xb782300d385d8f45ull
//   Config09: digest 0x0e1130f27be90dc9ull -> 0x8f0bc5b686e23174ull
//   Config09M: digest 0x8516eb5434e982c1ull -> 0x5d30ec2285a68178ull
//   Config15: digest 0x50f4291e221846edull -> 0x5df2a2b3a84f7b76ull
//   Config15M: digest 0x45c19d81b57dbc88ull -> 0xe2bbce408fa53fe5ull
//   Config16: digest 0xa40dc13dfc6020daull -> 0xe5490ce2a1846d7dull
//   Config16M: digest 0x77ab4693f93e9998ull -> 0x390d8334249099b5ull
//   CloseAllThenEntry: digest 0xa62c30d5de652cf0ull -> 0x4b3d91ffa0f69c81ull
//   CloseAllThenEntryM: digest 0xf1e300c1cbee3ebeull -> 0xba152a10f619600dull
//   Reversals: digest 0x71094a9d0a55d56bull -> 0x85ab8d3ad30e7a80ull
//   ReversalsM: digest 0x82cf4d57ffc988fbull -> 0xb3297d2c223a7179ull
//   Storm02: digest 0x67a916d5e5654ac9ull -> 0x3aa47b814572802aull
//   Storm02M: digest 0xb1c4092731c1aff0ull -> 0xb8ca64bd8507dbeeull
//   Storm05: digest 0x2cbd035e654563adull -> 0x74b6c57e807db2f8ull
//   Storm05M: digest 0x1d2d3cb30b645629ull -> 0x22d5a15ad4362603ull
//   Storm08: digest 0xe494e6047d8d3c34ull -> 0x28ace028251119ddull
//   Storm08M: digest 0x6de07fb9ae58e38eull -> 0x71f23b17dd0bf99bull
//   Storm10: digest 0xcf25a075e8eef342ull -> 0xccc2c863e0d5d3e1ull
//   Storm10M: digest 0xbb27a7d5326e7a78ull -> 0x7b27882019bddf5bull
//   Storm11: digest 0x48b4c85e44eec7a5ull -> 0x7b30960aaa73e808ull
//   Storm11M: digest 0x0f201229fac1e34dull -> 0xac63a88e56e6947dull
//   Storm12: digest 0x23dba443bd54a21bull -> 0xfab876286a135eecull
//   Storm12M: digest 0xb4a31c0afa9608a6ull -> 0xb0c798de0c745596ull
//   Storm16: digest 0x77e2ccbbf316ed69ull -> 0xdc90bbae776ef766ull
//   Storm16M: digest 0x149ce304657cb4beull -> 0x0c20a51b3bd998e8ull
//   Storm17: digest 0x0282eee14a50a3b2ull -> 0xf73d191cf77a83ceull
//   Storm18: digest 0x7f7d547d15124cbfull -> 0x762a1db564b521e7ull
//   Storm18M: digest 0x2f28268b47beabafull -> 0xd7afb66d7f652f3aull
//   Storm19: digest 0x31665db6fec7e215ull -> 0x5ea80be967b9e6c7ull
//   Storm19M: digest 0xdb3d4be8a73d6a37ull -> 0xfee7c214933ef463ull
//   Storm22: digest 0x8baa2f9d85197787ull -> 0xdc342ce7fdefeae9ull
//   Storm22M: digest 0x568459b941271e50ull -> 0xbd352e905cc9d934ull
//   Storm23: digest 0x3830c2ff0e888bdfull -> 0x1b528d1d603fa437ull
//   Storm23M: digest 0x7758f6756a947b75ull -> 0x4f41a22916afa081ull
// The resting-limit tick reach re-harvested it the same way (2 of 156 runs move): a
// calc_on_order_fills limit exit that closes the position held when it is placed, on
// the chart path and not yet reached where it is placed, rests at its tick-built
// threshold (RestingLimitTickReach, src/compat/pine/callback_lifecycle_rules.hpp),
// so the request's trigger price folds a new value into the source-layer fold, the
// recorded broker-state hash rows and the final hash. Every closed trade is unchanged
// in every Trade field, pass by pass (a per-trade %.17g dump with the three hash inputs
// taken out), as is every count; the same harvest against main 44eab7b1 reproduces
// every old row.
//   ConfigFlags103: digest 0x8d55c22cdbe324aaull -> 0x0d75274f1b2bf4edull
//   Storm02: digest 0x3aa47b814572802aull -> 0x34262d89d687ddc4ull
// expectation corrected (exit-scratch hash correction, 4 of 156 rows), because the exit-scratch folds (3c6f46d159, 4b5ef3dd28) and the removal of the scope-allocation counter fold (1b89731330 in this history) move the broker-state hash; the folds, trades and rows counts did not move; actual values taken from the normal build's mismatch output of test_publication_witness on 14da9f0d82, with private fixtures overlaid (harvest switch PINEFORGE_D2D_PUBLICATION_HARVEST; the earlier text of this note named PINEFORGE_P4_HARVEST, which belongs to the receipts test, and spoke of at_bar and folded values this test does not have: wording corrected in the 152-row re-pin, the four values are unchanged); provenance: private-fixture harvest and ctest output:
//   Config01: digest 0xe752de2dd7010863ull -> 0xa6f712d00de968fdull
//   ConfigFlags101: digest 0x19179db1a0eaed4dull -> 0x1ba869cc0d36c0f9ull
//   Config01M: digest 0x3fac346cf0dfd611ull -> 0x6ba06c205fe23d3eull
//   ConfigFlags101M: digest 0x828c1a8486de7dbcull -> 0xce3849680ad3a7b3ull
// expectation corrected (hash-fold correction, 152 of 156 rows), because the exit-scratch folds (3c6f46d159, whose presence bytes enter every run's hash, with the provider 4b5ef3dd28), the retirement and archived-family hash bytes of e86eaa3cf6 (92 of the 156 runs also move for it, 067b2f2e8 being part of that effect on this tree), the released-snapshot fold of c6f7fb23cc, the removal of the scope-allocation counter fold (1b89731330) and the released-entry key capture (af140b5d91, 7 rows) move the broker-state hash; the folds, trades and rows counts did not move; actual values taken from the normal build's mismatch output of test_publication_witness on 2cf32840b8, with private fixtures overlaid, and verified equal (digest and counts, 156 of 156) to the dump-mode output on the picks head; provenance: private-fixture harvest and ctest output:
//   Config02: digest 0xa7c6dc31b184c062ull -> 0x7afb9b6d8f596e5aull
//   ConfigFlags102: digest 0x77c5d6a390151224ull -> 0x161f627679071741ull
//   Config02M: digest 0xe56da321d367a98cull -> 0x674ba6b7434b6324ull
//   ConfigFlags102M: digest 0x3ddbee2abb471b98ull -> 0xbed441a4d9cfa483ull
//   Config03: digest 0x293c86957411946bull -> 0xd2744bb43e12768eull
//   ConfigFlags103: digest 0x2b40bd734ebdc592ull -> 0xeb7ef359f583e6b7ull
//   Config03M: digest 0xb65d642e8c865af1ull -> 0xad3f14259a62261bull
//   ConfigFlags103M: digest 0xb33b2a09cabb72faull -> 0xa63a9792c9d050a4ull
//   Config04: digest 0x8f2f44270196ded6ull -> 0xfc21bbfbdf3ce0f2ull
//   ConfigFlags104: digest 0x1477eaaef76fa4e5ull -> 0xc61d42427a9ee923ull
//   Config04M: digest 0x3e8e13fda49449b8ull -> 0x7aba10f501deebefull
//   ConfigFlags104M: digest 0x05a9ecb81182f743ull -> 0x802ac10be105f748ull
//   Config05: digest 0x9d89db71dda55713ull -> 0xb7488b32e4dc8b34ull
//   ConfigFlags105: digest 0xcd5f5482e46a73d6ull -> 0x3908d02596e246abull
//   Config05M: digest 0xc6ab3f6b28bc38beull -> 0x8b93a002cc29ca69ull
//   ConfigFlags105M: digest 0xb782300d385d8f45ull -> 0xdcc8c32e606730ceull
//   Config06: digest 0xc5c0924d42de3c09ull -> 0x97960c0287eef8bfull
//   ConfigFlags106: digest 0x61fbb144d4a4d992ull -> 0x90db63b00ae335b3ull
//   Config06M: digest 0x2d43d3b138cf9301ull -> 0x80906c52bd537497ull
//   ConfigFlags106M: digest 0x743fe463843c0c27ull -> 0xe3b3b55adc0a32baull
//   Config07: digest 0xd9d3e307fbd37083ull -> 0x0024b6e6530ee010ull
//   ConfigFlags107: digest 0xa1c5304d09ed840full -> 0xa028c28dd230cc4full
//   Config07M: digest 0x39a5c46ca9dde53cull -> 0x54dd9d81966ad4beull
//   ConfigFlags107M: digest 0x309e017c2cec1d99ull -> 0xd822d3bc8b3d1603ull
//   Config08: digest 0x74a00141ead9ff5bull -> 0x0aae3400fe7b0ec6ull
//   ConfigFlags108: digest 0x69bc8df63a3dae4cull -> 0xdb1ff9b03fa92e00ull
//   Config08M: digest 0xb0841837b9745ddbull -> 0x90958fb6b656162cull
//   ConfigFlags108M: digest 0x6e124ef876ee1eb7ull -> 0xb0fdc7c72a0b8d6aull
//   Config09: digest 0x8f0bc5b686e23174ull -> 0xd9af2da65ed814beull
//   ConfigFlags109: digest 0x5b094cce771a463dull -> 0xc898b92c29ceacbcull
//   Config09M: digest 0x5d30ec2285a68178ull -> 0xd1e36c3f2203fb1bull
//   ConfigFlags109M: digest 0xf5fedf3fd08d2537ull -> 0x782f025a07bc6a9dull
//   Config10: digest 0x3935ef7337848b09ull -> 0xaaa75d4717bc5a80ull
//   ConfigFlags110: digest 0x5459b04e304fe3bcull -> 0x683ad671194e8164ull
//   Config10M: digest 0x8c5b4dbb210ab0a4ull -> 0xaacd1ea0723f9644ull
//   ConfigFlags110M: digest 0x442b1334470df248ull -> 0xfbe3c3810f79a867ull
//   Config11: digest 0x20ebce3bc0c8f7e6ull -> 0x8f84f17ca6d852a4ull
//   ConfigFlags111: digest 0xd5244f565a53d0e7ull -> 0x2dee232799502c90ull
//   Config11M: digest 0x081b828e33c83b35ull -> 0xe488304398a50ec6ull
//   ConfigFlags111M: digest 0xf6a424933c89f0d7ull -> 0xce246a1dab6da4bdull
//   Config12: digest 0xe38f7c1d9184919dull -> 0x0fbab2990c9aeeb3ull
//   ConfigFlags112: digest 0xd35d36a03e4c76e3ull -> 0xe521f7a9033accbaull
//   Config12M: digest 0x80e51eb102d48540ull -> 0xfd0646244ccbb2f5ull
//   ConfigFlags112M: digest 0xea2bd7a7ab3457dfull -> 0x81ea581ad8b85608ull
//   Config13: digest 0xb5e16162f8b1aacdull -> 0xb7e7883a660840e0ull
//   ConfigFlags113: digest 0x2d185d8da34d06ecull -> 0xa4dd696972db475bull
//   Config13M: digest 0xdd48ef714c57ab37ull -> 0xc34985948e79cedeull
//   ConfigFlags113M: digest 0x641a157cadbd4246ull -> 0x0347c04abab68e0cull
//   Config14: digest 0x0790948e51f47fe7ull -> 0x6c7dac16f40fcd09ull
//   ConfigFlags114: digest 0x5ba816d3035e5910ull -> 0x882089d622978d78ull
//   Config14M: digest 0xbe6ede6df7757dabull -> 0x802c58ce7ee39a99ull
//   ConfigFlags114M: digest 0x26ae2e662c9d6e78ull -> 0x45679f9cdea3e267ull
//   Config15: digest 0x5df2a2b3a84f7b76ull -> 0xe559c62310330a23ull
//   ConfigFlags115: digest 0xef49d545aa0f75beull -> 0xc2ccc3c639558877ull
//   Config15M: digest 0xe2bbce408fa53fe5ull -> 0xb0c03e0353613510ull
//   ConfigFlags115M: digest 0x4f867143b7e68019ull -> 0xf05fb093f1e4c5c3ull
//   Config16: digest 0xe5490ce2a1846d7dull -> 0x0a451aa16915b27dull
//   ConfigFlags116: digest 0xf062830378fc647dull -> 0x4eaa502e0362e394ull
//   Config16M: digest 0x390d8334249099b5ull -> 0x27673be2e9db04e2ull
//   ConfigFlags116M: digest 0x7d87a7333c612748ull -> 0x2765e19adb95de0cull
//   CloseAllThenEntry: digest 0x4b3d91ffa0f69c81ull -> 0x02e260ca681c8565ull
//   CloseAllThenEntryM: digest 0xba152a10f619600dull -> 0x3265b286d4d80ab9ull
//   Reversals: digest 0x85ab8d3ad30e7a80ull -> 0xecaf36b336d5c113ull
//   ReversalsM: digest 0xb3297d2c223a7179ull -> 0x4343564e25faa1ecull
//   SameBarBatch: digest 0xf5d9032f4adc5537ull -> 0x829d128497aaa953ull
//   SameBarBatchM: digest 0xef2267ffe47d784aull -> 0x306419b1ebabc1a1ull
//   CloseOrderAdds: digest 0x71edee52fb9f0463ull -> 0x4ed26899b03125b8ull
//   CloseOrderAddsM: digest 0xe397d2974beb7820ull -> 0xc00405579a9256e4ull
//   DelayedStops: digest 0xaeb87857787eefa2ull -> 0xcefe9176b3b19817ull
//   DelayedStopsM: digest 0xa5372b833b3b72bbull -> 0x224bd4fd7724bba3ull
//   Storm01: digest 0x3262e4227877873full -> 0x2133afe83fc420e0ull
//   Storm01M: digest 0x81394cb53836347full -> 0x19b1148c1ff0fdf0ull
//   Storm02: digest 0x15805fc65c0f29b6ull -> 0x378f5458fc0fd639ull
//   Storm02M: digest 0xe80fe9b8c90b0717ull -> 0xf5edc6b1fa5b6382ull
//   Storm03: digest 0x3882198431226d3bull -> 0xed504d400e73a0a4ull
//   Storm03M: digest 0xe924c116ac2f7071ull -> 0xe52423d7f9d55f90ull
//   Storm04: digest 0x7fe213e69bacb416ull -> 0x1e75bfb6be4afbdeull
//   Storm04M: digest 0xcbf66004a097dd9aull -> 0x25ad16270696bfe5ull
//   Storm05: digest 0x3cc3f7f5cc18eb76ull -> 0x6f872868148f0f47ull
//   Storm05M: digest 0xff1b9ba9857e2a38ull -> 0x4dead068eccf99e6ull
//   Storm06: digest 0x46fca021365eabbdull -> 0x3f645186a6e8947full
//   Storm06M: digest 0xdab2e58f2a967d63ull -> 0x3d6b5a2e7477b130ull
//   Storm07: digest 0xed87ebd53e8541faull -> 0x5e43a6b123bc51d4ull
//   Storm07M: digest 0x256345301bd94835ull -> 0x131a3394b945a114ull
//   Storm08: digest 0x28ace028251119ddull -> 0x714db8ac130ceec8ull
//   Storm08M: digest 0x71f23b17dd0bf99bull -> 0xb39cef971cc617c9ull
//   Storm09: digest 0x5fa1c071ad028a37ull -> 0x5d21b1f48f6c7a20ull
//   Storm09M: digest 0x14a16ba1eb758cc5ull -> 0x96f809a423548991ull
//   Storm10: digest 0xf567da3fbfacb00dull -> 0x2338c2fa5e7546ebull
//   Storm10M: digest 0x7b27882019bddf5bull -> 0x0c455c597be73974ull
//   Storm11: digest 0x7b30960aaa73e808ull -> 0x8661b708cd4166a1ull
//   Storm11M: digest 0xac63a88e56e6947dull -> 0x502545578b9da7e4ull
//   Storm12: digest 0x87a06915ab1d1197ull -> 0x5e67296a46dd111aull
//   Storm12M: digest 0x2ae289eba8c327a2ull -> 0xed07912aaa8ddf68ull
//   Storm13: digest 0x696fd99ab074a767ull -> 0x267138db75da74a9ull
//   Storm13M: digest 0xc530a2795ae59349ull -> 0xaf056984880cf93bull
//   Storm14: digest 0x881d26217cfff80dull -> 0x2dc48464afea6beeull
//   Storm14M: digest 0xcff489d957517339ull -> 0xe88dcd2f79ef5b1eull
//   Storm15: digest 0xb328e1bd987feba1ull -> 0xb07f37a9108c525dull
//   Storm15M: digest 0xf9c9756c338f6137ull -> 0xf043bbfbace4116aull
//   Storm16: digest 0xdc90bbae776ef766ull -> 0x1dd11fb900462437ull
//   Storm16M: digest 0x0c20a51b3bd998e8ull -> 0x469c9b4062cdaf29ull
//   Storm17: digest 0x61704600822c212cull -> 0xbcf95b0093c857c7ull
//   Storm17M: digest 0x84fb2a12a9851d57ull -> 0x2c5efbaa6c97919bull
//   Storm18: digest 0x27958fc8642308b5ull -> 0xbb133afed9dd696dull
//   Storm18M: digest 0xea717abd95b56c25ull -> 0x8439ba82e664dc36ull
//   Storm19: digest 0xfb511ecf8c844d29ull -> 0x98c4e679bd99154bull
//   Storm19M: digest 0xae1737b7f19811f2ull -> 0x5b33f7146670b301ull
//   Storm20: digest 0xc2e4766c4468e0d1ull -> 0x5e7e094544680600ull
//   Storm20M: digest 0x50ef4cafe8ff7fbeull -> 0xf4a34d389d339c52ull
//   Storm21: digest 0x11106ad7d0d2096bull -> 0x0d51d4ee7ba538bcull
//   Storm21M: digest 0xaea3f255e672f9baull -> 0x609b13c67e94266eull
//   Storm22: digest 0xee1b5c3ae117bdc1ull -> 0xd7f6e57318853d23ull
//   Storm22M: digest 0xbd352e905cc9d934ull -> 0x07dbeb800970d3acull
//   Storm23: digest 0x1b528d1d603fa437ull -> 0xd583ab3e70872184ull
//   Storm23M: digest 0x4f41a22916afa081ull -> 0x6ff6580af9b84ce4ull
//   Storm24: digest 0x556e0bf179e8561eull -> 0xa28fa86075682afeull
//   Storm24M: digest 0xffa4d19d7e07cca7ull -> 0x7c788712939c7540ull
//   Legs01: digest 0x2257c1f1b017aff6ull -> 0x9aa88b09a92abc1cull
//   Legs01M: digest 0xdeeb42cf30042b94ull -> 0xb32d654e3efa737dull
//   LegsStops01: digest 0xcce81db4d82a5c84ull -> 0x04620fadf87aac3eull
//   LegsStops01M: digest 0x26925b94c1b0b053ull -> 0xf3d6af55ccead6fbull
//   Legs02: digest 0x290854a540c0effdull -> 0x1e72b9a72b68ef40ull
//   Legs02M: digest 0xa31bffc389143eaaull -> 0xd395ce24b19eafb0ull
//   LegsStops02: digest 0xf8a76370e77c0288ull -> 0x9ce25a4b0efe0f31ull
//   LegsStops02M: digest 0x249639bbcf988992ull -> 0x7be8e73f4688fae4ull
//   Legs03: digest 0xcc33c2bf5b9e3eb3ull -> 0x80f287ecfec5bcc7ull
//   Legs03M: digest 0xbb57583c687ffd41ull -> 0x3d174f97de50dd31ull
//   LegsStops03: digest 0x6bfd3259a98f9a50ull -> 0x4dd743f1c28b2d1dull
//   LegsStops03M: digest 0x649fef9865386a15ull -> 0x97716420d9efe484ull
//   Legs04: digest 0x8fa244580a1b5d71ull -> 0x468541ef12a7a976ull
//   Legs04M: digest 0xa9104fae5877598dull -> 0x1e6e9f1540f3fb6full
//   LegsStops04: digest 0xd0b576fc1ba1e92aull -> 0x642f4b6c93802323ull
//   LegsStops04M: digest 0x905b7c095270f8b8ull -> 0x60121232b02ab7ebull
//   Legs05: digest 0x2b3d7db72415c3ecull -> 0xf3a3203bafa45f45ull
//   Legs05M: digest 0x88fd0678c5020748ull -> 0xdb726556d623bbebull
//   LegsStops05: digest 0x7ee3974eb7d07a1eull -> 0xc6457362b6d17cb8ull
//   LegsStops05M: digest 0xf5c4797f33609847ull -> 0x6fad6e012b8d625full
//   Legs06: digest 0x6e7d43e693bec002ull -> 0x5aefd0e1eb18beafull
//   Legs06M: digest 0x2fc1828cff3085f2ull -> 0x2ec14c1c30427b10ull
//   LegsStops06: digest 0x0015322d33dc00beull -> 0xea2ccb9efc9d290dull
//   LegsStops06M: digest 0x3014ef9c76c328adull -> 0x5f31bd6b34652529ull
//   TwoEntries: digest 0x3c8710fd441285b6ull -> 0x9ad8fba2cc490dc5ull
//   TwoEntriesM: digest 0x02c530fc3ea1c8adull -> 0x8d0e4f1ac54d88eeull
//   PyramidLots: digest 0x243689d4eeaf8d3bull -> 0x5d058fdc156e1da3ull
//   PyramidLotsM: digest 0x7c425d1716c9a5a2ull -> 0xcc1127fec7e57afeull
//   LegBesideClose: digest 0x1559b022773e0baeull -> 0x699845774175fb25ull
//   LegBesideCloseM: digest 0x2b0bb872ebf141d2ull -> 0xab2c011dd1ee9c05ull
//   TwoLegsOnly: digest 0x1e97c755ea7f6e5full -> 0x0c31894af43756feull
//   TwoLegsOnlyM: digest 0x8b4283e07b576d5full -> 0x76f452189310b4e9ull
//   LegsApart: digest 0xaef3fc2d3d2e942dull -> 0xa3070e90c57e1b4dull
//   LegsApartM: digest 0x650d1b75fc17cdb7ull -> 0x6a968fd0abbf1ffbull
// expectation corrected (100 of 156 rows); harvested by the generator (-DPINEFORGE_D2D_PUBLICATION_HARVEST) on a
// cloud build of 2f39bb6c. The table above was last harvested at 1.13.0 (5a99df49). On 5c8e5a41 the same 100 rows
// already differ from it (digest 100, source folds 7, closed trades 18); the commits since then (3216b32c changes
// trades; 1d50de6e changes events) move 11 of them again (digest 11, closed trades 5); which commit moves which row
// was NOT COMPARED. Against the table above:
// digest 100, source folds 7, closed trades 23, recorded rows 0 (the other 56 rows are byte-identical):
//   Config01: digest 0xa6f712d00de968fdull -> 0x5cd164c7f6bab7f6ull
//   ConfigFlags101: digest 0x1ba869cc0d36c0f9ull -> 0x7ebdae61786f437bull
//   Config01M: digest 0x6ba06c205fe23d3eull -> 0xaa3ae6962e036080ull
//   ConfigFlags101M: digest 0xce3849680ad3a7b3ull -> 0x034d700a2cd0bf2full
//   Config02: digest 0x7afb9b6d8f596e5aull -> 0x6185bf7376e2bd20ull
//   ConfigFlags102: digest 0x161f627679071741ull -> 0x8d0b9a6d3546892bull
//   Config02M: digest 0x674ba6b7434b6324ull -> 0xa7395bd2e72d1b2cull
//   ConfigFlags102M: digest 0xbed441a4d9cfa483ull -> 0xa408712c9045710aull
//   Config03: digest 0xd2744bb43e12768eull -> 0xb441839034f1953full
//   ConfigFlags103: digest 0xeb7ef359f583e6b7ull -> 0x8d7ef7f73aed9ee7ull
//   Config03M: digest 0xad3f14259a62261bull -> 0x78a2792dd0b42a96ull
//   ConfigFlags103M: digest 0xa63a9792c9d050a4ull -> 0x354763fa54d56a45ull
//   ConfigFlags104: digest 0xc61d42427a9ee923ull -> 0x7fbab759a0fec0a6ull
//   ConfigFlags104M: digest 0x802ac10be105f748ull -> 0x937347d2331c2a4dull
//   Config05: digest 0xb7488b32e4dc8b34ull -> 0x5f3ad561bf9e3368ull
//   ConfigFlags105: digest 0x3908d02596e246abull -> 0xb5310c345237971aull
//   Config05M: digest 0x8b93a002cc29ca69ull -> 0xc5c50113724e0ad2ull
//   ConfigFlags105M: digest 0xdcc8c32e606730ceull -> 0xc6cecc192f843779ull
//   Config07: digest 0x0024b6e6530ee010ull -> 0xe3ba7c8267aa287bull; trades 48 -> 54
//   ConfigFlags107: digest 0xa028c28dd230cc4full -> 0x3e11e833a3bf1decull; trades 22 -> 21
//   Config07M: digest 0x54dd9d81966ad4beull -> 0x99092808f1916f13ull; trades 48 -> 54
//   ConfigFlags107M: digest 0xd822d3bc8b3d1603ull -> 0xcbd4b87986c3362full; trades 23 -> 22
//   Config08: digest 0x0aae3400fe7b0ec6ull -> 0x70e7f32ae14ed30full
//   ConfigFlags108: digest 0xdb1ff9b03fa92e00ull -> 0xc32852de976cba7eull
//   Config08M: digest 0x90958fb6b656162cull -> 0xdcce5328536da8e5ull
//   ConfigFlags108M: digest 0xb0fdc7c72a0b8d6aull -> 0x5b880ee69d742934ull
//   Config09: digest 0xd9af2da65ed814beull -> 0xdbc2487f73b96062ull
//   ConfigFlags109: digest 0xc898b92c29ceacbcull -> 0x41aac79bc2dd85e9ull
//   Config09M: digest 0xd1e36c3f2203fb1bull -> 0xf4b6edaf6f3b56e4ull
//   ConfigFlags109M: digest 0x782f025a07bc6a9dull -> 0xfbc8c748afcdaed3ull
//   Config10: digest 0xaaa75d4717bc5a80ull -> 0x698f5cc39e76ef2aull
//   ConfigFlags110: digest 0x683ad671194e8164ull -> 0x81b586b504520528ull
//   Config10M: digest 0xaacd1ea0723f9644ull -> 0xe3f8599474753a5bull
//   ConfigFlags110M: digest 0xfbe3c3810f79a867ull -> 0xefc3d2cec331b990ull
//   Config11: digest 0x8f84f17ca6d852a4ull -> 0xea5ee5823170590aull; trades 60 -> 63
//   ConfigFlags111: digest 0x2dee232799502c90ull -> 0xc4899ef454e541c6ull; trades 17 -> 20
//   Config11M: digest 0xe488304398a50ec6ull -> 0xbc3ceade9164a563ull; trades 60 -> 63
//   ConfigFlags111M: digest 0xce246a1dab6da4bdull -> 0xa421058ee56d287eull; trades 17 -> 19
//   Config12: digest 0x0fbab2990c9aeeb3ull -> 0x4b2aeadb4d4cbfc6ull
//   ConfigFlags112: digest 0xe521f7a9033accbaull -> 0xc39510fa4716ca32ull
//   Config12M: digest 0xfd0646244ccbb2f5ull -> 0xd21447d6edb95eacull
//   ConfigFlags112M: digest 0x81ea581ad8b85608ull -> 0xcda1390d86a113a7ull
//   Config13: digest 0xb7e7883a660840e0ull -> 0x26698ad191149612ull
//   ConfigFlags113: digest 0xa4dd696972db475bull -> 0x2dc456611f87a733ull
//   Config13M: digest 0xc34985948e79cedeull -> 0x19c3a71e4e9a8e1eull
//   ConfigFlags113M: digest 0x0347c04abab68e0cull -> 0xfbef26fc96f43008ull
//   Config14: digest 0x6c7dac16f40fcd09ull -> 0x7900ab84ac061aacull
//   ConfigFlags114: digest 0x882089d622978d78ull -> 0x885a51b123ea20f0ull
//   Config14M: digest 0x802c58ce7ee39a99ull -> 0xf633142793d67f5full; trades 40 -> 39
//   ConfigFlags114M: digest 0x45679f9cdea3e267ull -> 0x3a0f8f15e30da36cull; trades 66 -> 65
//   Config15: digest 0xe559c62310330a23ull -> 0x100d38b4071a5dc7ull
//   Config15M: digest 0xb0c03e0353613510ull -> 0x072f8f47292c4eddull
//   Config16: digest 0x0a451aa16915b27dull -> 0x472f38c5a8455bb3ull; trades 54 -> 51
//   ConfigFlags116: digest 0x4eaa502e0362e394ull -> 0x0ae98aba51b53286ull
//   Config16M: digest 0x27673be2e9db04e2ull -> 0xf67486bc9bde1ee4ull; trades 54 -> 51
//   ConfigFlags116M: digest 0x2765e19adb95de0cull -> 0xf72c7811b608605aull
//   Storm01: digest 0x2133afe83fc420e0ull -> 0x7b3599eb3466de12ull
//   Storm01M: digest 0x19b1148c1ff0fdf0ull -> 0x157d8e316dbb6e29ull
//   Storm02: digest 0x378f5458fc0fd639ull -> 0x6365738f6fe18c62ull
//   Storm02M: digest 0xf5edc6b1fa5b6382ull -> 0x4f7032eac6782348ull
//   Storm03: digest 0xed504d400e73a0a4ull -> 0x12c84608e26fab3aull
//   Storm03M: digest 0xe52423d7f9d55f90ull -> 0xff848912e686b368ull
//   Storm04: digest 0x1e75bfb6be4afbdeull -> 0x6ade0a88c1f994f3ull
//   Storm04M: digest 0x25ad16270696bfe5ull -> 0x9e689579a504c381ull
//   Storm05: digest 0x6f872868148f0f47ull -> 0xc06525801126f657ull
//   Storm05M: digest 0x4dead068eccf99e6ull -> 0xd80c85a5465b5374ull
//   Storm06: digest 0x3f645186a6e8947full -> 0x4bb2ced9fe760dafull
//   Storm06M: digest 0x3d6b5a2e7477b130ull -> 0x97034a317bf2f2b3ull
//   Storm07: digest 0x5e43a6b123bc51d4ull -> 0x470825e1ec1ecce8ull
//   Storm07M: digest 0x131a3394b945a114ull -> 0x84b9bcc85dd8557cull
//   Storm08: digest 0x714db8ac130ceec8ull -> 0xa99b505e5e86020bull; folds 81 -> 82; trades 14 -> 15
//   Storm08M: digest 0xb39cef971cc617c9ull -> 0xeddc5fda9d345791ull; folds 81 -> 82; trades 14 -> 15
//   Storm11: digest 0x8661b708cd4166a1ull -> 0xae3bdc0c65ca618aull
//   Storm11M: digest 0x502545578b9da7e4ull -> 0xc63aa1ab246798aaull
//   Storm12: digest 0x5e67296a46dd111aull -> 0x6a6c0da08933254full
//   Storm12M: digest 0xed07912aaa8ddf68ull -> 0x3c10b26c0fe83a2bull
//   Storm13: digest 0x267138db75da74a9ull -> 0xb197c2f55c9f641eull
//   Storm13M: digest 0xaf056984880cf93bull -> 0x0bcce2a1e3c8d376ull
//   Storm14: digest 0x2dc48464afea6beeull -> 0x725f582f84f6e699ull
//   Storm14M: digest 0xe88dcd2f79ef5b1eull -> 0xcab88d8d7e252001ull
//   Storm15: digest 0xb07f37a9108c525dull -> 0x76faa7be7036e1c6ull
//   Storm15M: digest 0xf043bbfbace4116aull -> 0xf94819fe44238076ull
//   Storm16: digest 0x1dd11fb900462437ull -> 0x00f409577f82f930ull; trades 18 -> 17
//   Storm16M: digest 0x469c9b4062cdaf29ull -> 0x6e86cc47dac4bbf6ull; trades 18 -> 17
//   Storm17: digest 0xbcf95b0093c857c7ull -> 0xc557a22917996b11ull
//   Storm17M: digest 0x2c5efbaa6c97919bull -> 0xee468df21e91d6d9ull; folds 78 -> 77; trades 17 -> 16
//   Storm18: digest 0xbb133afed9dd696dull -> 0x89beefbf7b5c9bbdull
//   Storm18M: digest 0x8439ba82e664dc36ull -> 0x343d19d46f9d195full
//   Storm19: digest 0x98c4e679bd99154bull -> 0x3af28a51da128606ull
//   Storm19M: digest 0x5b33f7146670b301ull -> 0x3d22bda37b57ef12ull
//   Storm20: digest 0x5e7e094544680600ull -> 0x8e3b17a5941372b0ull
//   Storm20M: digest 0xf4a34d389d339c52ull -> 0x2b5510877074d983ull
//   Storm21: digest 0x0d51d4ee7ba538bcull -> 0x127543fc6f41b568ull
//   Storm21M: digest 0x609b13c67e94266eull -> 0x4e19478a776b8fffull
//   Storm22: digest 0xd7f6e57318853d23ull -> 0x52f4f4425518a4deull; folds 76 -> 74; trades 19 -> 17
//   Storm22M: digest 0x07dbeb800970d3acull -> 0x3ff52d71ae7098f3ull; folds 76 -> 74; trades 19 -> 17
//   Storm23: digest 0xd583ab3e70872184ull -> 0xc5fc69d6df7ac30aull; folds 87 -> 86; trades 28 -> 27
//   Storm23M: digest 0x6ff6580af9b84ce4ull -> 0x2c976a105b997525ull; folds 87 -> 86; trades 28 -> 27
//   Storm24: digest 0xa28fa86075682afeull -> 0xbf117bd4f211fcdcull; trades 25 -> 24
//   Storm24M: digest 0x7c788712939c7540ull -> 0x41e28073620f4165ull; trades 25 -> 24
// expectation corrected (12 of 156 rows) after the commits since the last harvest on 2f39bb6c (4147fcf8 and 7d0cfc5b,
// long weekly feeds; b9a92108 and 1ba01da1, the exits of a reversal); which commit moves which row was NOT COMPARED.
// Harvested by the generator (-DPINEFORGE_D2D_PUBLICATION_HARVEST) on a cloud build of 1ba01da1. Against the table
// above: digest 12, source folds 1, closed trades 5, recorded rows 0 (the other 144 rows are byte-identical):
//   ConfigFlags112: digest 0xc39510fa4716ca32ull -> 0x48cbfe11283994d7ull; trades 19 -> 22
//   ConfigFlags112M: digest 0xcda1390d86a113a7ull -> 0x4991bad3e270a026ull; trades 19 -> 22
//   Config16: digest 0x472f38c5a8455bb3ull -> 0x6971fa8955904ce5ull; trades 51 -> 54
//   Config16M: digest 0xf67486bc9bde1ee4ull -> 0xb0dd480f8dce4670ull; trades 51 -> 54
//   Storm13: digest 0xb197c2f55c9f641eull -> 0x33f3b2476e29ba3aull
//   Storm13M: digest 0x0bcce2a1e3c8d376ull -> 0x75a1d0002c8e51d4ull
//   Storm14: digest 0x725f582f84f6e699ull -> 0xc38774796ef5981full
//   Storm14M: digest 0xcab88d8d7e252001ull -> 0x69fd8c730980e9c2ull
//   Storm22: digest 0x52f4f4425518a4deull -> 0x4d6720d2f834b54aull; folds 74 -> 76; trades 17 -> 18
//   Storm22M: digest 0x3ff52d71ae7098f3ull -> 0x55344bfb1f88019cull
//   Storm24: digest 0xbf117bd4f211fcdcull -> 0xd68f615fd5eb4191ull
//   Storm24M: digest 0x41e28073620f4165ull -> 0xf1c381d9329dc67aull
// expectation corrected (pyramiding records without a declared quantity step, 14 of 156 runs move), because such a run keeps
// the records and folds them once a close books one out of fill order. 12 runs keep every closed trade and move only their
// digest. Storm19 and Storm19M admit one more entry: the tree without the rule books the same trades, field by field, when the
// run declares a step of 0.01. Harvested on 7d698c55:
//   Config11: digest 0xea5ee5823170590a -> 0x5c13c7ba4d128489
//   Config11M: digest 0xbc3ceade9164a563 -> 0xfc13085f6dd6ab81
//   Storm09: digest 0x5d21b1f48f6c7a20 -> 0x0f5e3a4f8d5a8d12
//   Storm09M: digest 0x96f809a423548991 -> 0x34b11b3808a61a10
//   Storm13: digest 0x33f3b2476e29ba3a -> 0xfaf9eeaedbe4298b
//   Storm13M: digest 0x75a1d0002c8e51d4 -> 0x5be23ad85021c36c
//   Storm18: digest 0x89beefbf7b5c9bbd -> 0x049ad560f1f3732a
//   Storm18M: digest 0x343d19d46f9d195f -> 0xe87be637d17498dd
//   Storm19: digest 0x3af28a51da128606 -> 0xb9f256041b40396e; trades 20 -> 21
//   Storm19M: digest 0x3d22bda37b57ef12 -> 0x921dce6eacb2c6e1; trades 21 -> 22
//   Storm22: digest 0x4d6720d2f834b54a -> 0x88b81324cc89b1be
//   Storm22M: digest 0x55344bfb1f88019c -> 0x9126a74be9d38188
//   Storm23: digest 0xc5fc69d6df7ac30a -> 0x90f6c905c40d7344
//   Storm23M: digest 0x2c976a105b997525 -> 0xa9e477e1153b33fc
// expectation corrected (entry records for every declared quantity step, 34 of 156 runs move), because a run that declares a
// step of 0.25 now keeps and folds the FIFO entry records too. All 34 keep their closed trades, source folds and recorded rows
// and move only their digest. The tree before the rule passes the table above. Harvested on e56ebcaa:
//   Config02: digest 0x6185bf7376e2bd20 -> 0x3ce3681391369570
//   Config02M: digest 0xa7395bd2e72d1b2c -> 0x325053e46390059c
//   Config03: digest 0xb441839034f1953f -> 0x0a2d990843f93b92
//   Config03M: digest 0x78a2792dd0b42a96 -> 0x26d55c1f7a1df2c8
//   Config04: digest 0xfc21bbfbdf3ce0f2 -> 0x99eaeb147526e85c
//   Config04M: digest 0x7aba10f501deebef -> 0x698f1fef05e55db1
//   Config05: digest 0x5f3ad561bf9e3368 -> 0xb80d859c01e7e0d6
//   Config05M: digest 0xc5c50113724e0ad2 -> 0xbee07adb6f2f62ac
//   Config06: digest 0x97960c0287eef8bf -> 0xdab46ddba1194891
//   Config06M: digest 0x80906c52bd537497 -> 0x777c07c298fca8fe
//   Config12: digest 0x4b2aeadb4d4cbfc6 -> 0xb49b7ebc56b53385
//   Config12M: digest 0xd21447d6edb95eac -> 0x797b81fca60ef0fd
//   Config13: digest 0x26698ad191149612 -> 0x26374ccb9e6d9d0e
//   Config13M: digest 0x19c3a71e4e9a8e1e -> 0x9aefe2238798fcba
//   Config14: digest 0x7900ab84ac061aac -> 0x12d8c9e3bb5e97d3
//   Config14M: digest 0xf633142793d67f5f -> 0x23078741eace1e49
//   ConfigFlags105: digest 0xb5310c345237971a -> 0x03d13d0dba4c9a6c
//   ConfigFlags105M: digest 0xc6cecc192f843779 -> 0xb92f1d65d7e45f86
//   ConfigFlags106: digest 0x90db63b00ae335b3 -> 0x29720ad14ac5ba65
//   ConfigFlags106M: digest 0xe3b3b55adc0a32ba -> 0x612ccea50c685727
//   ConfigFlags110: digest 0x81b586b504520528 -> 0x82c73ed49f723fb3
//   ConfigFlags110M: digest 0xefc3d2cec331b990 -> 0xf4deb579bedc7f97
//   ConfigFlags111: digest 0xc4899ef454e541c6 -> 0x2c6c86f1693363a8
//   ConfigFlags111M: digest 0xa421058ee56d287e -> 0x59c86790e09b1b31
//   ConfigFlags112: digest 0x48cbfe11283994d7 -> 0x7c2038131e6e5718
//   ConfigFlags112M: digest 0x4991bad3e270a026 -> 0x1d70dd838f8f8661
//   ConfigFlags113: digest 0x2dc456611f87a733 -> 0x56cb066298140e47
//   ConfigFlags113M: digest 0xfbef26fc96f43008 -> 0x552f7d71d1727fe5
//   ConfigFlags114: digest 0x885a51b123ea20f0 -> 0xc97820007b2d5b94
//   ConfigFlags114M: digest 0x3a0f8f15e30da36c -> 0x0b14c5a12de12b8e
//   ConfigFlags115: digest 0xc2ccc3c639558877 -> 0x2c118038eab52b41
//   ConfigFlags115M: digest 0xf05fb093f1e4c5c3 -> 0xdea4f04f5f697c71
//   ConfigFlags116: digest 0x0ae98aba51b53286 -> 0xf31fe8b40f25b93f
//   ConfigFlags116M: digest 0xf72c7811b608605a -> 0xdb8a787342b9430f
// digest-only: #1196 / #1182 OCA group key in the folded state; folds, trades and rows
// unchanged (this test's own printout on the merged head):
//   ConfigFlags103: digest 0x8d7ef7f73aed9ee7 -> 0x93638ad308813e93
//   ConfigFlags103M: digest 0x354763fa54d56a45 -> 0x8f08fa722d7b4ef6
//   Storm02M: digest 0x4f7032eac6782348 -> 0xc006721cf8f1e419
//   Storm05: digest 0xc06525801126f657 -> 0x12a113a5ac7fcfe2
//   Storm05M: digest 0xd80c85a5465b5374 -> 0xf2bf27e3fa01898e
//   Storm08: digest 0xa99b505e5e86020b -> 0xe7d66dfb66cc434e
//   Storm08M: digest 0xeddc5fda9d345791 -> 0x9d2caa6115bd46c5
//   Storm10: digest 0x2338c2fa5e7546eb -> 0x6aca55bfe7f967f4
//   Storm10M: digest 0x0c455c597be73974 -> 0x4dabea210e565e6d
//   Storm19M: digest 0x921dce6eacb2c6e1 -> 0xc0798e3f4e133902
//   Storm22: digest 0x88b81324cc89b1be -> 0xe3b537471cc8acd4
//   Storm22M: digest 0x9126a74be9d38188 -> 0x53f2bf20fb73d07c
//   Storm23M: digest 0xa9e477e1153b33fc -> 0xe6aa0a466cc583b3
// digest-only: #1204 loss-day count (c0646995 class); folds, trades and rows unchanged
// (this test's own printout on the merged head):
//   CloseAllThenEntry: digest 0x02e260ca681c8565 -> 0x6225b78d621d6071
//   CloseAllThenEntryM: digest 0x3265b286d4d80ab9 -> 0xed08123fc28a33e5
//   CloseOrderAdds: digest 0x4ed26899b03125b8 -> 0xfc03157c0cf1a097
//   CloseOrderAddsM: digest 0xc00405579a9256e4 -> 0xf3941fc704374219
//   Config01: digest 0x5cd164c7f6bab7f6 -> 0xdfa00de552dc6ee4
//   Config01M: digest 0xaa3ae6962e036080 -> 0x2a8760ca19a3c557
//   Config02: digest 0x3ce3681391369570 -> 0xe6d4acc35ebb80a8
//   Config02M: digest 0x325053e46390059c -> 0x804946aedab47a73
//   Config03: digest 0x0a2d990843f93b92 -> 0xb8038123e3842273
//   Config03M: digest 0x26d55c1f7a1df2c8 -> 0x293aefb3ff504d40
//   Config04: digest 0x99eaeb147526e85c -> 0xb8691b51e42cc835
//   Config04M: digest 0x698f1fef05e55db1 -> 0xb9df0c78b6a6f345
//   Config05: digest 0xb80d859c01e7e0d6 -> 0xf6faf02d71bb71e4
//   Config05M: digest 0xbee07adb6f2f62ac -> 0x01f12f8bc92610c7
//   Config06: digest 0xdab46ddba1194891 -> 0x736c28f8c745eb3e
//   Config06M: digest 0x777c07c298fca8fe -> 0x1cf4c87223985a94
//   Config07: digest 0xe3ba7c8267aa287b -> 0x3b584a9ec94e17cb
//   Config07M: digest 0x99092808f1916f13 -> 0x6935ad11488d9445
//   Config08: digest 0x70e7f32ae14ed30f -> 0x2fb54f04c6cfbd2b
//   Config08M: digest 0xdcce5328536da8e5 -> 0xbd9d0cb17c12657d
//   Config09: digest 0xdbc2487f73b96062 -> 0xcced072ae963b158
//   Config09M: digest 0xf4b6edaf6f3b56e4 -> 0x482d23d34daca20f
//   Config10: digest 0x698f5cc39e76ef2a -> 0x905e345b393a1095
//   Config10M: digest 0xe3f8599474753a5b -> 0xfb309b25678d54a8
//   Config11: digest 0x5c13c7ba4d128489 -> 0x7321aa0d78dc9813
//   Config11M: digest 0xfc13085f6dd6ab81 -> 0x503406639f774e75
//   Config12: digest 0xb49b7ebc56b53385 -> 0xb76731ec6a0e586c
//   Config12M: digest 0x797b81fca60ef0fd -> 0x8fe9ea82bce9c5c5
//   Config13: digest 0x26374ccb9e6d9d0e -> 0xe7f19c170bf5e645
//   Config13M: digest 0x9aefe2238798fcba -> 0xdf484bb38f190c73
//   Config14: digest 0x12d8c9e3bb5e97d3 -> 0x5867ce9e470bc454
//   Config14M: digest 0x23078741eace1e49 -> 0x5a9e347336238c1d
//   Config15: digest 0x100d38b4071a5dc7 -> 0x62949bac8c706dd3
//   Config15M: digest 0x072f8f47292c4edd -> 0xba4afc610dfd1fc1
//   Config16: digest 0x6971fa8955904ce5 -> 0xd53279ddcb50dc1a
//   Config16M: digest 0xb0dd480f8dce4670 -> 0xd5d7053f18638c93
//   ConfigFlags101: digest 0x7ebdae61786f437b -> 0x3996d67ae3ca6097
//   ConfigFlags101M: digest 0x034d700a2cd0bf2f -> 0x5d7616e968885fee
//   ConfigFlags102: digest 0x8d0b9a6d3546892b -> 0xb3e41b607cdb0334
//   ConfigFlags102M: digest 0xa408712c9045710a -> 0x4551d064c6ad0088
//   ConfigFlags104: digest 0x7fbab759a0fec0a6 -> 0xc13a374831d28db9
//   ConfigFlags104M: digest 0x937347d2331c2a4d -> 0x7ba8e7360f839be2
//   ConfigFlags105: digest 0x03d13d0dba4c9a6c -> 0xb2ccc07c98c97ca9
//   ConfigFlags105M: digest 0xb92f1d65d7e45f86 -> 0x7f1011c41055f7d4
//   ConfigFlags106: digest 0x29720ad14ac5ba65 -> 0x31ac57f48f762fcf
//   ConfigFlags106M: digest 0x612ccea50c685727 -> 0x8818f1d0cc332b14
//   ConfigFlags107: digest 0x3e11e833a3bf1dec -> 0x33ceb9b5ac1cb8fb
//   ConfigFlags107M: digest 0xcbd4b87986c3362f -> 0xd91188579cf3f79f
//   ConfigFlags108: digest 0xc32852de976cba7e -> 0x93618f2bad9ed419
//   ConfigFlags108M: digest 0x5b880ee69d742934 -> 0xcf0e6e3ce7d3ba71
//   ConfigFlags109: digest 0x41aac79bc2dd85e9 -> 0x7a1fda04f2d03a6a
//   ConfigFlags109M: digest 0xfbc8c748afcdaed3 -> 0x93f11c856d40d43e
//   ConfigFlags110: digest 0x82c73ed49f723fb3 -> 0x144bbd3f14fc4cb3
//   ConfigFlags110M: digest 0xf4deb579bedc7f97 -> 0x09dfdce592969cfc
//   ConfigFlags111: digest 0x2c6c86f1693363a8 -> 0x6f1dc22d7e35ceff
//   ConfigFlags111M: digest 0x59c86790e09b1b31 -> 0x01990f330c4898bb
//   ConfigFlags112: digest 0x7c2038131e6e5718 -> 0x479bb401769e6c9b
//   ConfigFlags112M: digest 0x1d70dd838f8f8661 -> 0x547ad9c151a440e6
//   ConfigFlags113: digest 0x56cb066298140e47 -> 0x19e1576088ca1634
//   ConfigFlags113M: digest 0x552f7d71d1727fe5 -> 0xed24431563b0be57
//   ConfigFlags114: digest 0xc97820007b2d5b94 -> 0x2afec0e0ebc2e452
//   ConfigFlags114M: digest 0x0b14c5a12de12b8e -> 0x115342f013b93da2
//   ConfigFlags115: digest 0x2c118038eab52b41 -> 0x5d7eb551beb975d9
//   ConfigFlags115M: digest 0xdea4f04f5f697c71 -> 0xeafa370e42e63ae1
//   DelayedStops: digest 0xcefe9176b3b19817 -> 0x1b87524789be6a72
//   DelayedStopsM: digest 0x224bd4fd7724bba3 -> 0x528122305a4ee981
//   Legs01: digest 0x9aa88b09a92abc1c -> 0xeb50509c1aa2db61
//   Legs01M: digest 0xb32d654e3efa737d -> 0xdf4a6639fc01a1ab
//   Legs02: digest 0x1e72b9a72b68ef40 -> 0x35151f1e0360dd2f
//   Legs02M: digest 0xd395ce24b19eafb0 -> 0x9895f03453041c29
//   Legs05: digest 0xf3a3203bafa45f45 -> 0xd32a30ea08733475
//   Legs05M: digest 0xdb726556d623bbeb -> 0xcca5726b3c4f54cb
//   Legs06: digest 0x5aefd0e1eb18beaf -> 0x177440e1b3bc977d
//   Legs06M: digest 0x2ec14c1c30427b10 -> 0x3913d2640c5713ce
//   LegsStops01: digest 0x04620fadf87aac3e -> 0xd9fba0fbf0aec633
//   LegsStops01M: digest 0xf3d6af55ccead6fb -> 0x4ed22b03a86f7958
//   LegsStops02: digest 0x9ce25a4b0efe0f31 -> 0x7ff9a01c35a60e06
//   LegsStops02M: digest 0x7be8e73f4688fae4 -> 0xbf6ca9726d507559
//   LegsStops03: digest 0x4dd743f1c28b2d1d -> 0x6167088a26833f55
//   LegsStops03M: digest 0x97716420d9efe484 -> 0x0328b768c2364dfa
//   LegsStops04: digest 0x642f4b6c93802323 -> 0xf3f7ed175b6ebbe5
//   LegsStops04M: digest 0x60121232b02ab7eb -> 0x94256fcf01b4d0a3
//   LegsStops05: digest 0xc6457362b6d17cb8 -> 0xa6921883de2d0d70
//   LegsStops05M: digest 0x6fad6e012b8d625f -> 0x2c75fa9cb892f7db
//   LegsStops06: digest 0xea2ccb9efc9d290d -> 0x3937f1c0a28dc6cd
//   LegsStops06M: digest 0x5f31bd6b34652529 -> 0xe9d226f9e113687e
//   Reversals: digest 0xecaf36b336d5c113 -> 0x3fb7001f8d80909a
//   ReversalsM: digest 0x4343564e25faa1ec -> 0x3e62b7ef35b8e72b
//   SameBarBatch: digest 0x829d128497aaa953 -> 0x3f6a6186e7c85d98
//   SameBarBatchM: digest 0x306419b1ebabc1a1 -> 0xd9078e8d6d206733
//   Storm01: digest 0x7b3599eb3466de12 -> 0x081c5d9c6ef3bd8a
//   Storm01M: digest 0x157d8e316dbb6e29 -> 0x2e8565785a6da0eb
//   Storm02: digest 0x6365738f6fe18c62 -> 0x55976ff9746d784a
//   Storm03: digest 0x12c84608e26fab3a -> 0xb4c8d704c4f46664
//   Storm03M: digest 0xff848912e686b368 -> 0x48f6992c24d7938a
//   Storm04: digest 0x6ade0a88c1f994f3 -> 0x9ae820e79f208d18
//   Storm04M: digest 0x9e689579a504c381 -> 0xc01fa7a10dcc12a5
//   Storm06: digest 0x4bb2ced9fe760daf -> 0x716857c564da39c8
//   Storm06M: digest 0x97034a317bf2f2b3 -> 0xc70a23476e112ba5
//   Storm07: digest 0x470825e1ec1ecce8 -> 0xfaf407f00ecc585b
//   Storm07M: digest 0x84b9bcc85dd8557c -> 0x93c8fcbf4a6ce2ce
//   Storm09: digest 0x0f5e3a4f8d5a8d12 -> 0x8599417dc8aa3266
//   Storm09M: digest 0x34b11b3808a61a10 -> 0xfb3fa7f4cee46de6
//   Storm11: digest 0xae3bdc0c65ca618a -> 0xba63148e812548c6
//   Storm11M: digest 0xc63aa1ab246798aa -> 0xb51541739e15cd43
//   Storm12: digest 0x6a6c0da08933254f -> 0x9d978d45c7b3656c
//   Storm12M: digest 0x3c10b26c0fe83a2b -> 0x2cc3abcd267a859a
//   Storm14: digest 0xc38774796ef5981f -> 0xa052de2c005e8dc2
//   Storm14M: digest 0x69fd8c730980e9c2 -> 0xf1eac0f5bd0616e7
//   Storm15: digest 0x76faa7be7036e1c6 -> 0x716a22c0f5abeeca
//   Storm15M: digest 0xf94819fe44238076 -> 0x305d464524c1e1b8
//   Storm16: digest 0x00f409577f82f930 -> 0xc64ddd6356ecd386
//   Storm16M: digest 0x6e86cc47dac4bbf6 -> 0x776407cc5f22d788
//   Storm17: digest 0xc557a22917996b11 -> 0x4635c5dee22dd6de
//   Storm17M: digest 0xee468df21e91d6d9 -> 0xd594078eeece5438
//   Storm18: digest 0x049ad560f1f3732a -> 0x9113aadd8da33d98
//   Storm18M: digest 0xe87be637d17498dd -> 0x21971a23867230e3
//   Storm19: digest 0xb9f256041b40396e -> 0xa4c475fe5abab254
//   Storm20: digest 0x8e3b17a5941372b0 -> 0x7302fe2aa68bc6e0
//   Storm20M: digest 0x2b5510877074d983 -> 0x2f9c188c43132c0a
//   Storm21: digest 0x127543fc6f41b568 -> 0x12572a966fcc8097
//   Storm21M: digest 0x4e19478a776b8fff -> 0x4330ab2fca865431
//   Storm23: digest 0x90f6c905c40d7344 -> 0x8d42056ec103c8b1
//   Storm24: digest 0xd68f615fd5eb4191 -> 0x2c9c39c1ef1368a8
//   Storm24M: digest 0xf1c381d9329dc67a -> 0x901a33b0ae321e25
// digest-only: #1128 post-close order bookkeeping (unfilled closes and the pyramiding-cap
// admission) in the folded state; folds, trades and rows unchanged (this test's own
// printout on the merged head):
//   Storm13: digest 0xfaf9eeaedbe4298b -> 0xc59d8b1b750550c9
//   Storm13M: digest 0x5be23ad85021c36c -> 0x644b21704f46b0fe
// expectation corrected (#1128: a second same-direction entry behind a reversal is refused
// at pyramiding 1; TradingView reading on #1055, case 2a), taken from this test's own
// printout on the merged head:
//   ConfigFlags116: digest 0xf31fe8b40f25b93f -> 0xd8e4bf50b7c337a5, trades 21 -> 18
//   ConfigFlags116M: digest 0xdb8a787342b9430f -> 0xe54f937e53fb224c, trades 21 -> 18
// expectation corrected (every digest in the table below, now this tree's own printout); folds, trades and rows unchanged
// digest-only: #1248 market cascade depth (a working placement) and market fill depth (the
// execution adapter), each folded only when non-zero, in the folded state; folds, trades and
// rows unchanged (this test's own printout on 3ce2df70):
//   Storm18: digest 0xceeb062387779a6d -> 0xbe9f1eed2c9e956c
//   Storm23: digest 0x53d8e780c5b8ed03 -> 0xd9458ac015a7ded4
// Regenerated from engine output at 6777f061; moved by #1355 (engine train merge 874624f6); no TradingView-cited row.
// digest-only: #1370 same-bar limit levels (ed9cd0aa; the table still matched at its parent
// f4ed6bd7). Traced with this test's measurement mode (-DPINEFORGE_D2D_PUBLICATION_DUMP) on both
// trees: the first change is the recorded broker-state hash at bar row 29; folds, trades and rows
// are unchanged, and all 19 closed trades keep their times, prices, quantities and P&L, with only
// the entry incarnation moving on 6 of them. The new digest is this test's own printout on
// ed9cd0aa, the same on every later tree through 958350ed; no TradingView-cited row:
//   Config13: digest 0x92d3e3d909196db2 -> 0x8870069ce2f44ba6
// expectation corrected (8 of 156 rows), taken from this test's own printout on the integrated
// tree; each run's first differing closed trade was traced with this test's measurement mode
// (-DPINEFORGE_D2D_PUBLICATION_DUMP) on the trees before and after the change.
// #1403: a market close issued in an order-fill recalculation fills at the bar's next price
// point (TradingView reading on #1403: close_all closes the remaining contracts within the same
// bar, at the bar's next price point after the fill). First differing closed trade per run:
//   Storm05: trade 8, exit time and price (the close_all fills on its entry's bar, not at the
//     next bar's open)
//   Storm18: trade 1, exit time and price (the same)
//   Storm19: trade 21, exit price and exit order (the close_all fills ahead of a bracket exit)
//   ConfigFlags103: trade 49, exit price and exit order (the same)
//   Storm05M: trade 17, quantity and exit order (the close_all takes the whole lot)
//   Storm19M: first difference: a later close_all record absent; inferred: the lot was already
//     closed at an earlier same-bar point (#1403)
// #1263 (case 2, TradingView reading on #1263): under close_entries_rule "ANY" an opposite market
// strategy.order() nets its own units first, and a same-bar named close of the still-open lots
// is placed after it. First differing closed trade per run:
//   Config15: trade 6, exit order only (the opposite order closes the lot under its own id)
//   Config15M: trade 6, exit order only (the same)
// The later quantity and P&L moves in these runs follow from the first events above (inferred,
// not traced row by row). Counts: Storm05 folds 80 -> 81; Storm05M folds 82 -> 81, trades
// 18 -> 17; Storm19 folds 82 -> 83, trades 21 -> 22; Storm19M folds 83 -> 82, trades 22 -> 21;
// the other four keep their folds and trades, and every row keeps its rows count.
// digest-only: #1346, a default percent-of-equity limit entry for a long position is sized
// when it is placed, is refused there when its margin does not fit, and keeps that size when
// it fills; a short entry keeps the existing sizing. 34 runs move; folds, trades and rows
// unchanged. No TradingView side: engine digest; no TradingView-cited row:
//   ConfigFlags101: digest 0xf9842c856459fde8 -> 0x1118fb33af275b3c
//   ConfigFlags101M: digest 0x25c5f7a826c9410d -> 0x36cc8911f18f43f2
//   Config03: digest 0x4cf5eb748074732f -> 0x0f48090250e60846
//   ConfigFlags103: digest 0x741f44a59ce98015 -> 0x830ca5c3d0e02b11
//   Config03M: digest 0x8552641aba91d898 -> 0xad3344de3bc0848e
//   ConfigFlags103M: digest 0x798fe7b60bfd4f9a -> 0x945aa9230e78ea5f
//   Config04: digest 0x08e8bef5bc8c1aa1 -> 0x24c7d93e91e4f571
//   ConfigFlags104: digest 0x1fac147996cd9c56 -> 0x2df9e608e4f7fa3f
//   Config04M: digest 0xb875ece3a1b28276 -> 0x57e32c11f435a7b0
//   ConfigFlags104M: digest 0x409d33f6725127fb -> 0x95e9b998643c1e01
//   Config07: digest 0xa81130331003a2c4 -> 0x3b9e04d4dfdc426e
//   ConfigFlags107: digest 0x5be2ba059bd60e3c -> 0xa6fa49538cf648d6
//   Config07M: digest 0x9db9dd95cc9280fc -> 0x9457c1845c878223
//   ConfigFlags107M: digest 0x9c1e3525f13c3606 -> 0xdd0912e3eab61fe6
//   Config08: digest 0xa461adecd321ff8e -> 0xae0ed706ae62737a
//   Config08M: digest 0x18010e067cf26ef1 -> 0x9828c7b3118b2fe7
//   Config09: digest 0x4b675168dd38ccdc -> 0x6aba5044283e96f2
//   ConfigFlags109: digest 0xe26d10fc877b1f59 -> 0x3c2c11e266d7569e
//   Config09M: digest 0x525f531cc9018dfa -> 0x799f517faa2bdf25
//   ConfigFlags109M: digest 0x162f57f314028b63 -> 0x100bcd9beb726507
//   ConfigFlags110: digest 0x270e9f15a0eb3b4e -> 0x4da8a6a616b01671
//   ConfigFlags110M: digest 0xc6f37d46375d2a81 -> 0xa3f8c335d31f89e1
//   Config12: digest 0xf6ebb06e5db2d610 -> 0x36e057104dd12161
//   Config12M: digest 0x6ec919af18934558 -> 0x2d7f24d581f46b67
//   Config13: digest 0x8870069ce2f44ba6 -> 0x454e64fefba29103
//   ConfigFlags113: digest 0x936ec8eddf71cd12 -> 0x7a6ba0219da79a64
//   Config13M: digest 0xa124d52e10127145 -> 0xdcb7e36476ca6375
//   ConfigFlags113M: digest 0x4643064c22c06bea -> 0x095a5ae7eb6dc041
//   Config14: digest 0x3cbdd65a867cbed7 -> 0x1592ae66f2ac153e
//   ConfigFlags114: digest 0x42d16e1fc705af73 -> 0xc20e2dedfea4cbae
//   Config14M: digest 0x9fef85c9a5fe3b94 -> 0x1e99da935b0de775
//   ConfigFlags114M: digest 0xc4e1181ca06eaea1 -> 0xe852c70bc4b1be0a
//   ConfigFlags116: digest 0x6f8392b9a8229815 -> 0x442e2fbe7e8381a3
//   ConfigFlags116M: digest 0x456b69cbf6093bd6 -> 0x6e22bb3dcbfd2181
// expectation corrected (#1265 own-price limit, 14 of 156 rows, each a magnifier run), because
// #1265 fills an inside-bar order's limit and an exit limit at their own price. Digest-only:
// folds, trades and rows unchanged (this test's own printout on fb0e7ccb with #1265, by a
// print-only patch that is not in this tree):
//   ConfigFlags108M: digest 0x579862c90ef1d3b1 -> 0xd3992b27e81557d5
//   ConfigFlags109M: digest 0x100bcd9beb726507 -> 0xae7c05b9c902fc28
//   Storm24M: digest 0x2d2e5b3ab5e71773 -> 0xccd15f18595424dd
//   Legs01M: digest 0xae6188690092c63b -> 0xe4c78e1b0d30bb3e
//   Legs02M: digest 0x2674e148e3b8b9da -> 0x3c9191ee597862c9
//   Legs03M: digest 0x36001efd1180cddd -> 0xf24bf028decc9c8b
//   Legs04M: digest 0xebc2b9d65a3d1d88 -> 0xe40c0a6ee7df8fb6
//   Legs05M: digest 0x0388ab3176136791 -> 0xbfd198d802206929
//   Legs06M: digest 0x6df5a68cf0bb0d17 -> 0xfbbd4f6f93d2afd5
//   TwoEntriesM: digest 0xe520754312addc19 -> 0x61ae6eb96f086264
//   PyramidLotsM: digest 0xab3af9978ae4d7ce -> 0xcee08b34e1d5a612
//   LegBesideCloseM: digest 0xc735e8207c025ec6 -> 0x6b85f993b91ff717
//   TwoLegsOnlyM: digest 0x221d45dd620edc0c -> 0xd47541cdfd511659
//   LegsApartM: digest 0xd75fa81acf9a8d0d -> 0x70e1002346327a97
// An exit order's requested percentage, now part of the adapter's broker-state hash fold,
// re-harvested it the same way on this base (156 of 156 runs move; folds, closed trades,
// hash rows and every dumped trade field unchanged).
// Re-harvested on the order machine's tree (version 5, rules 1 to 25): 156 of the 156
// runs are re-pinned here. Each moved value is one of: close names and comments (rule 5),
// an exit on each lot and none without a lot (rule 10), default sizes (rule 18), entries
// at the call (rules 4, 6 and 7), fills on the bar's path and at the next open (rules 1,
// 3 and 13), the test's own calls (a strategy.cancel before an opposite entry; the
// arguments of its close calls), and the broker-state hash's own field list.
// Harvested whole on the f26 tree with -DPINEFORGE_D2D_PUBLICATION_HARVEST (this TU unchanged); no row by hand.
// Sizes in percent of equity keep six digits (piece 252). The order book of version 5 gives every
// other move of these shapes, as ruled on 18 December.
// expectation corrected (16 of 156 rows), with the digests this test prints for its runs.
// An exit by a distance now gets its place in the queue when its lot opens, as an exit by a fixed price
// did (measured on TradingView with owned scripts, 2026-12-22). The digest folds that place.
// Folds, closed trades and hash rows are unchanged in every run.
// expectation corrected (kPinned, 156 of 156 values), because a script's settings, account, orders,
// open lots and used bars are folded in another form (docs/pages/abi-stability.md, "Broker v22,
// consumer v14"): a call's id, comment and text, for one, as words and no longer as the numbers
// under which a run keeps them. A margin call has its name as key and holds the equity and the need
// of the look that found the money missing. In Config04, Config04M, Config14 and Config14M the
// run-up or drawdown of one trade also ends in TradingView's digit now, as recorded there in two
// runs. The counts of folds, closed trades and hash rows did not move in any run.
// expectation corrected (32 of 156 values), because the state's number tells more than before. A better
// price of an exit's trail notes what the trail asks for as that exit's last call, as TradingView does
// (Storm03, 18, 19 and 23; recorded with owned scripts, December 2026). A trail whose start has had
// its pause is told apart from one that still waits for it (Storm01, 18 and 19). The peak that the
// largest drawdown starts from also takes in an equity where what is open has neither won nor lost
// (Config14; recorded). A lot's best and worst return in percent are worked out from its prices and
// one unit (recorded), so they move by at most 5e-8 of their value (Config01, 04, 07, 09, 11, 14 and
// 15, ConfigFlags101, 102, 103 and 109). No order, price, unit, profit or trade moves in any run, and
// the counts of folds, closed trades and hash rows are the stored ones.
//   Config01: digest 0x961cec60f87e5789 -> 0x7244507fe834be6b
//   ConfigFlags101: digest 0xc90d0974b752d556 -> 0xc61834932fd4c2d0
//   Config01M: digest 0xe2be66d37f909e4f -> 0x7b3b5f90325f9fe2
//   ConfigFlags101M: digest 0x57d2797327019222 -> 0x358bff7910457072
//   ConfigFlags102: digest 0xf8a7f5ae58978835 -> 0x6e579cd216b6d543
//   ConfigFlags102M: digest 0x725c8c35fd9307c9 -> 0x3e39d16692ae38f4
//   ConfigFlags103: digest 0x9c7f9c52b38f2670 -> 0xda0c21685e5d73e8
//   ConfigFlags103M: digest 0x6fc6b61eb3ae5c16 -> 0x567c44438478d2d3
//   Config04: digest 0xa0c5b830598cba09 -> 0x632b246a2fd864fd
//   Config04M: digest 0x53d784404281bc56 -> 0x9a762af5c3128589
//   Config07: digest 0xfcaaebcfc4cf17ec -> 0x138849d56e441fa2
//   Config07M: digest 0xeae74c8eb3b17330 -> 0x987ede4760d86e55
//   Config09: digest 0x959cd0715a8067cc -> 0xacf7222343f3c7fd
//   ConfigFlags109: digest 0x0b8f6a97ca53ccae -> 0x137dfa34ca988fb4
//   Config09M: digest 0xd58e359446ac0b65 -> 0xd2e8e77929084a45
//   ConfigFlags109M: digest 0xffcc7c223359d04c -> 0x3d72be7f5ce03065
//   Config11: digest 0x9d8959581f3e718e -> 0xf08048bd42976eb7
//   Config11M: digest 0xb84ec9fd12c926f4 -> 0x4c52160eaddf64bf
//   Config14: digest 0x3477a8cfdef6a24c -> 0x4fc644c5782c92bf
//   Config14M: digest 0xe4376d5a876e7981 -> 0x1940591c29d9b9b4
//   Config15: digest 0x1a89fee345937669 -> 0x51896cb6556db889
//   Config15M: digest 0x28d1806a4411feb2 -> 0x44aa84935bd09d61
//   Storm01: digest 0x69b9920c18025635 -> 0xb09ab9262b807275
//   Storm01M: digest 0x3dc2448a608a4d12 -> 0x009022eb5da8299f
//   Storm03: digest 0x7dc0d7408301a336 -> 0x99394398777254c7
//   Storm03M: digest 0x995d9dc4ed1869e1 -> 0xc1093ebf66717d7c
//   Storm18: digest 0xfb74b1986e78995d -> 0x461c87872f8ba5b0
//   Storm18M: digest 0x51bf967e373969e2 -> 0xfaa27e009bc5ceaa
//   Storm19: digest 0x72c803595eeb2ecd -> 0x2c511265693392d4
//   Storm19M: digest 0x0b615eb5662a3dc4 -> 0xf98ef183ea8afb4e
//   Storm23: digest 0xe2cf9bdb73c5623e -> 0x9aa30255c8fc9f4e
//   Storm23M: digest 0x55bd24721209c6ce -> 0xac5f8ff22333988d
constexpr Pinned kPinned[] = {
    {"Config01", 0x7244507fe834be6bull, 144, 46, 144},
    {"ConfigFlags101", 0x13e821f5b9399e5full, 144, 50, 144},
    {"Config01M", 0x7b3b5f90325f9fe2ull, 144, 46, 144},
    {"ConfigFlags101M", 0xc02b1c8e6d31c3b6ull, 144, 50, 144},
    {"Config02", 0xe0c73be5d8bd8200ull, 48, 10, 48},
    {"ConfigFlags102", 0xb2b1a4bbf11dcaeeull, 144, 57, 144},
    {"Config02M", 0xe9a9f0df3b65f8a5ull, 48, 10, 48},
    {"ConfigFlags102M", 0x3859fcf5684ee1f1ull, 144, 57, 144},
    {"Config03", 0xdc75e84ec0804696ull, 144, 53, 144},
    {"ConfigFlags103", 0xe998d06f60eaccceull, 155, 54, 144},
    {"Config03M", 0x6069f69c54de09d0ull, 144, 53, 144},
    {"ConfigFlags103M", 0x0538430a5c33e545ull, 155, 54, 144},
    {"Config04", 0x632b246a2fd864fdull, 144, 18, 144},
    {"ConfigFlags104", 0x0340d87ca3dc87a6ull, 48, 17, 48},
    {"Config04M", 0x9a762af5c3128589ull, 144, 18, 144},
    {"ConfigFlags104M", 0x440c66edb9e8d406ull, 48, 17, 48},
    {"Config05", 0xfc84bc42214dc912ull, 48, 12, 48},
    {"ConfigFlags105", 0x0b9f6393f0e4a209ull, 48, 13, 48},
    {"Config05M", 0xd25c93083b09238bull, 48, 12, 48},
    {"ConfigFlags105M", 0x516ee53743664b6cull, 48, 13, 48},
    {"Config06", 0xb5ab15d3c4b46e84ull, 48, 6, 48},
    {"ConfigFlags106", 0x91459b482d234252ull, 48, 5, 48},
    {"Config06M", 0xe19c7cd120a60befull, 48, 6, 48},
    {"ConfigFlags106M", 0xee58ee1ea16a3a3full, 48, 5, 48},
    {"Config07", 0x138849d56e441fa2ull, 144, 48, 144},
    {"ConfigFlags107", 0x78992e1c1c59b557ull, 48, 21, 48},
    {"Config07M", 0x987ede4760d86e55ull, 144, 48, 144},
    {"ConfigFlags107M", 0x47d81e042b20a0b9ull, 48, 21, 48},
    {"Config08", 0x17888966305841fcull, 48, 12, 48},
    {"ConfigFlags108", 0x374a162084531706ull, 48, 15, 48},
    {"Config08M", 0x02b24b87545737c7ull, 48, 12, 48},
    {"ConfigFlags108M", 0x3377d94edf07fa52ull, 48, 15, 48},
    {"Config09", 0xacf7222343f3c7fdull, 144, 59, 144},
    {"ConfigFlags109", 0x1f5a95f166ce119cull, 144, 36, 144},
    {"Config09M", 0xd2e8e77929084a45ull, 144, 59, 144},
    {"ConfigFlags109M", 0x10cace7756917486ull, 144, 36, 144},
    {"Config10", 0x1a04f5d816e943a6ull, 48, 17, 48},
    {"ConfigFlags110", 0x3279b5e6cf3daf46ull, 48, 12, 48},
    {"Config10M", 0x981d84217a7833e8ull, 48, 17, 48},
    {"ConfigFlags110M", 0x456f8963c7b5ed8dull, 48, 12, 48},
    {"Config11", 0xf08048bd42976eb7ull, 144, 64, 144},
    {"ConfigFlags111", 0x20682e3ddfc2538dull, 48, 17, 48},
    {"Config11M", 0x4c52160eaddf64bfull, 144, 64, 144},
    {"ConfigFlags111M", 0x14b881d029b98964ull, 48, 17, 48},
    {"Config12", 0x19b96647018d7718ull, 144, 48, 144},
    {"ConfigFlags112", 0x17648a8de937ed81ull, 144, 23, 144},
    {"Config12M", 0xa261897d6cc1d605ull, 144, 48, 144},
    {"ConfigFlags112M", 0xaa66e6aa029c4eb4ull, 144, 23, 144},
    {"Config13", 0xff62f2edab7dd62eull, 48, 19, 48},
    {"ConfigFlags113", 0xf90136a6e3a08c7cull, 48, 21, 48},
    {"Config13M", 0x7dbf46149d1c69b1ull, 48, 19, 48},
    {"ConfigFlags113M", 0x6d6a64ba487e4bb8ull, 48, 21, 48},
    {"Config14", 0x4fc644c5782c92bfull, 144, 44, 144},
    {"ConfigFlags114", 0x3f86b368653d3b2cull, 144, 64, 144},
    {"Config14M", 0x1940591c29d9b9b4ull, 144, 44, 144},
    {"ConfigFlags114M", 0x3bfaadb53410d1c2ull, 144, 64, 144},
    {"Config15", 0x51896cb6556db889ull, 144, 47, 144},
    {"ConfigFlags115", 0x56be3e2f01578745ull, 48, 6, 48},
    {"Config15M", 0x44aa84935bd09d61ull, 144, 47, 144},
    {"ConfigFlags115M", 0x594ed846263b6901ull, 48, 6, 48},
    {"Config16", 0x8aaf8c2d13867c7eull, 144, 50, 144},
    {"ConfigFlags116", 0xee227b9b4b268c41ull, 48, 18, 48},
    {"Config16M", 0x059930ad6809dc53ull, 144, 50, 144},
    {"ConfigFlags116M", 0xee8940f387451c30ull, 48, 18, 48},
    {"CloseAllThenEntry", 0x9bc9ae3661ce1b56ull, 40, 17, 40},
    {"CloseAllThenEntryM", 0x8f8b0bdb3e5f747full, 40, 17, 40},
    {"Reversals", 0xeaef8213f8f96cafull, 40, 16, 40},
    {"ReversalsM", 0xd9cdea50aa994a6full, 40, 16, 40},
    {"SameBarBatch", 0x4e2b787de5b63336ull, 36, 20, 36},
    {"SameBarBatchM", 0x761ca364b067d133ull, 36, 20, 36},
    {"CloseOrderAdds", 0x9311dd7a69681e39ull, 36, 22, 36},
    {"CloseOrderAddsM", 0xa7900e1409f9fa3dull, 36, 22, 36},
    {"DelayedStops", 0x846ad9ed549fee74ull, 62, 20, 40},
    {"DelayedStopsM", 0x761bccbe27242056ull, 62, 20, 40},
    {"Storm01", 0xb09ab9262b807275ull, 43, 14, 43},
    {"Storm01M", 0x009022eb5da8299full, 43, 14, 43},
    {"Storm02", 0x18ec46f0b45c79b4ull, 59, 11, 42},
    {"Storm02M", 0xa8c441c4fc0795a9ull, 59, 11, 42},
    {"Storm03", 0x99394398777254c7ull, 41, 17, 41},
    {"Storm03M", 0xc1093ebf66717d7cull, 41, 17, 41},
    {"Storm04", 0x92172007d1a28067ull, 54, 23, 54},
    {"Storm04M", 0xf01010e9e7d2f8b9ull, 54, 23, 54},
    {"Storm05", 0x4c2951b292fa7af3ull, 75, 20, 53},
    {"Storm05M", 0x837ebfe7d597b43dull, 75, 20, 53},
    {"Storm06", 0xe5bdc945a9ff0371ull, 40, 13, 40},
    {"Storm06M", 0x3cda94fc12ae99f4ull, 40, 13, 40},
    {"Storm07", 0x355f700e59cd9a1bull, 55, 16, 55},
    {"Storm07M", 0x878f751cc9aaf38cull, 55, 16, 55},
    {"Storm08", 0xe58dda09eb3418cbull, 78, 16, 58},
    {"Storm08M", 0x9ac360a0e5cbe937ull, 78, 16, 58},
    {"Storm09", 0x214ea94a7204dbe0ull, 48, 20, 48},
    {"Storm09M", 0x58f3353fb365ecfeull, 48, 20, 48},
    {"Storm10", 0x6ef9aeff51e0e826ull, 61, 16, 57},
    {"Storm10M", 0x686d1a02e55aa35bull, 61, 16, 57},
    {"Storm11", 0xbaf3fba7e5c9bc9cull, 59, 21, 59},
    {"Storm11M", 0x44fcdfcb7b3d19a1ull, 59, 21, 59},
    {"Storm12", 0x6fc5fb3a813c5c8cull, 84, 23, 56},
    {"Storm12M", 0xdb0e64b91b98bdb8ull, 84, 23, 56},
    {"Storm13", 0x42da4ce3bd47b66full, 46, 26, 46},
    {"Storm13M", 0x1b68aaf3eace39e1ull, 46, 26, 46},
    {"Storm14", 0x9f9246d5b1fa9d4eull, 46, 16, 46},
    {"Storm14M", 0x470d67523bed4c2dull, 46, 16, 46},
    {"Storm15", 0x8b80f62696c063b9ull, 43, 12, 43},
    {"Storm15M", 0x42bcc20309c4df61ull, 43, 12, 43},
    {"Storm16", 0xed54f6b5cedefe75ull, 58, 17, 58},
    {"Storm16M", 0x336b7cf1dea687a1ull, 58, 17, 58},
    {"Storm17", 0x7cde17db997d2f67ull, 76, 22, 54},
    {"Storm17M", 0x17e3209f1d988127ull, 76, 22, 54},
    {"Storm18", 0x29efe3c2dd7ca5a8ull, 76, 25, 49},
    {"Storm18M", 0x61c742f6640c38e6ull, 76, 25, 49},
    {"Storm19", 0x06cc8c4bc03bd632ull, 79, 24, 49},
    {"Storm19M", 0xf5acbbf237390825ull, 79, 24, 49},
    {"Storm20", 0x026d8f222f7c5f0aull, 46, 12, 42},
    {"Storm20M", 0x432b12d8d5dcc65eull, 46, 12, 42},
    {"Storm21", 0xe65836bb99692817ull, 47, 13, 47},
    {"Storm21M", 0x4a36ea8e2f22cdbcull, 47, 13, 47},
    {"Storm22", 0xe35e60c2af63a932ull, 70, 18, 50},
    {"Storm22M", 0x43f17e69d0956b05ull, 70, 18, 50},
    {"Storm23", 0x8529a4673373fce8ull, 81, 28, 54},
    {"Storm23M", 0x77f09619339cadb9ull, 81, 28, 54},
    {"Storm24", 0x28c13cf5b9371a5eull, 54, 24, 54},
    {"Storm24M", 0xfb6fd4b1a55135bcull, 54, 24, 54},
    {"Legs01", 0x5d4c717e247576d6ull, 30, 6, 30},
    {"Legs01M", 0x005954a47a024d37ull, 30, 6, 30},
    {"LegsStops01", 0x5f38b993a56f9874ull, 30, 6, 30},
    {"LegsStops01M", 0x42db6a5ed2dddca2ull, 30, 6, 30},
    {"Legs02", 0xc5ea418c53a5b8d3ull, 30, 6, 30},
    {"Legs02M", 0x07330e63f56a6abfull, 30, 6, 30},
    {"LegsStops02", 0x529167b929bc2633ull, 30, 6, 30},
    {"LegsStops02M", 0xcc69927f6265ae9dull, 30, 6, 30},
    {"Legs03", 0x29732219c0d4cfd0ull, 30, 6, 30},
    {"Legs03M", 0x76fd79bbcd1b1dcbull, 30, 6, 30},
    {"LegsStops03", 0x7ec370f2b2713e11ull, 30, 6, 30},
    {"LegsStops03M", 0x45ecf1596ea25ec7ull, 30, 6, 30},
    {"Legs04", 0xdffe1d7bd3c28b3cull, 30, 6, 30},
    {"Legs04M", 0x5d519f2a77e00707ull, 30, 6, 30},
    {"LegsStops04", 0xd6bbd7583e3f1326ull, 30, 6, 30},
    {"LegsStops04M", 0x30d9e8469186caf6ull, 30, 6, 30},
    {"Legs05", 0xfd1faf2559872baeull, 30, 6, 30},
    {"Legs05M", 0x0d480ec92c432ff6ull, 30, 6, 30},
    {"LegsStops05", 0xbe33cf0489d48008ull, 30, 6, 30},
    {"LegsStops05M", 0xe5333625ff833c5eull, 30, 6, 30},
    {"Legs06", 0x7dd42ae7298195afull, 30, 6, 30},
    {"Legs06M", 0xb0f198bf470b33c1ull, 30, 6, 30},
    {"LegsStops06", 0x8c0560bd5c30e2ddull, 30, 6, 30},
    {"LegsStops06M", 0xd36a8b326819283aull, 30, 6, 30},
    {"TwoEntries", 0x6cc9088beb3e5377ull, 30, 2, 30},
    {"TwoEntriesM", 0x33da694266dab61bull, 30, 2, 30},
    {"PyramidLots", 0xc1eccab16a9d2bbbull, 30, 4, 30},
    {"PyramidLotsM", 0xbecd963310dfb3f8ull, 30, 4, 30},
    {"LegBesideClose", 0xe0579dc7d0cacdceull, 30, 2, 30},
    {"LegBesideCloseM", 0x9d65008d3b8cf13full, 30, 2, 30},
    {"TwoLegsOnly", 0xb431e4f3bddc9862ull, 30, 2, 30},
    {"TwoLegsOnlyM", 0x58f6c3242b6cf7b5ull, 30, 2, 30},
    {"LegsApart", 0x2359bcccc09b8bb9ull, 30, 2, 30},
    {"LegsApartM", 0x57534d97eb5c0751ull, 30, 2, 30},
};
