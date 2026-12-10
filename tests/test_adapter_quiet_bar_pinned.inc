// expectation corrected (F09, 1 of 276 rows), because the REALTIME range-end
// hook no longer re-marks the stored point or re-folds hashed extremes; harvested
// against 227c2236 and the corrected 8da00ac9 runtime tree. Only the recorded-row
// digest moves; boundary/trade/final hashes and counts stay identical:
//   Stream/0/1: rows 0xca31c77c5a63ae01ull -> 0x8c7324fade164a50ull
// expectation corrected (G + L source money fold, 110 of 276 rows), because the source layer's fold (pineforge-source-adapter/v4) now folds the adapter's G + L source money (gains and losses, two realized-money accumulators) wherever their sum differs from the engine's running net profit; every closed trade is unchanged in every Trade field, as are the counts and net profits; harvested with this TU's own switch on the tree that adds the G + L money:
//   Random02/0/1: boundary 0x23c5ef1dd3dd7befull -> 0x0b6509e69384691aull; rows 0x9d6061d013de4f2dull -> 0x2446e9ce790e8950ull
//   Random02/0/0: boundary 0x23c5ef1dd3dd7befull -> 0x0b6509e69384691aull
//   Random02/1/1: boundary 0xeda8dd9b04dd5171ull -> 0xd9b975ecbba66cc1ull; rows 0x92dae6f76960708cull -> 0x04099bcd77418920ull
//   Random02/1/0: boundary 0xeda8dd9b04dd5171ull -> 0xd9b975ecbba66cc1ull
//   Random03/0/1: boundary 0x8efdccf7ffce778full -> 0x55f5fbb1ad46af78ull; rows 0x4e448bd28567a84eull -> 0x91c200dd67f2c6d3ull; final 0xf89c3da9a246c56aull -> 0xae6a17ed7812bfd1ull
//   Random03/0/0: boundary 0x8efdccf7ffce778full -> 0x55f5fbb1ad46af78ull; final 0xf89c3da9a246c56aull -> 0xae6a17ed7812bfd1ull
//   Random03/1/1: boundary 0xa984da78281a6f67ull -> 0xb587dcd78562fc33ull; rows 0x23192b37dc9451faull -> 0xefbf3dbd57d0d024ull; final 0x58cc7ecc091d34d7ull -> 0x35ee7a28303aa6c5ull
//   Random03/1/0: boundary 0xa984da78281a6f67ull -> 0xb587dcd78562fc33ull; final 0x58cc7ecc091d34d7ull -> 0x35ee7a28303aa6c5ull
//   Random04/0/1: boundary 0xd280c250b0a5c7e1ull -> 0x1ac71820aa7472f6ull; rows 0x3f346416821514d1ull -> 0xc41eab81ee457dd2ull; final 0x4baafe4f5ce072deull -> 0x697574dbf62c8ea2ull
//   Random04/0/0: boundary 0xd280c250b0a5c7e1ull -> 0x1ac71820aa7472f6ull; final 0x4baafe4f5ce072deull -> 0x697574dbf62c8ea2ull
//   Random04/1/1: boundary 0xb7bd621548544961ull -> 0x6cd2901c7ff5ce8eull; rows 0x44175452c39d8931ull -> 0xa5a45a69ac5a66ecull; final 0x8a1e40bc7b77aca8ull -> 0x65a20dcd9f1980a1ull
//   Random04/1/0: boundary 0xb7bd621548544961ull -> 0x6cd2901c7ff5ce8eull; final 0x8a1e40bc7b77aca8ull -> 0x65a20dcd9f1980a1ull
//   Random05/1/1: boundary 0xa01aa2d37370ef27ull -> 0xdf482d00a8b5e374ull
//   Random05/1/0: boundary 0xa01aa2d37370ef27ull -> 0xdf482d00a8b5e374ull
//   Random06/0/1: boundary 0x3f691ea6c5b82a94ull -> 0x93905ddd8a40a8e9ull; rows 0x95903f8eb6032786ull -> 0xab6c94fe61d304bcull; final 0x07dd12270224ae8aull -> 0xdbab6a336c90c65eull
//   Random06/0/0: boundary 0x3f691ea6c5b82a94ull -> 0x93905ddd8a40a8e9ull; final 0x07dd12270224ae8aull -> 0xdbab6a336c90c65eull
//   Random06/1/1: boundary 0xed98de32895886baull -> 0x09d7fe0f1aa61b3full; rows 0xc10b04b6ed43f4eaull -> 0x676cd5f3f8ed4300ull; final 0x9cbe3e2d9e23fb08ull -> 0x1347015357d2d8a6ull
//   Random06/1/0: boundary 0xed98de32895886baull -> 0x09d7fe0f1aa61b3full; final 0x9cbe3e2d9e23fb08ull -> 0x1347015357d2d8a6ull
//   Random07/0/1: boundary 0x38a6916856b137f8ull -> 0xdf808db11dde4c8aull; rows 0x3aa6e1f6474d849bull -> 0xbf2e34a504ca5333ull
//   Random07/0/0: boundary 0x38a6916856b137f8ull -> 0xdf808db11dde4c8aull
//   Random07/1/1: boundary 0x9bff9a3da19955ccull -> 0x08510ec5518f91a6ull; rows 0xf21f6b0c16a83c13ull -> 0x6082d5a6943988d9ull
//   Random07/1/0: boundary 0x9bff9a3da19955ccull -> 0x08510ec5518f91a6ull
//   Random08/0/1: boundary 0xeea57cda5350bb04ull -> 0x940251d9fc1847a8ull; rows 0x2f1e61ea38fb2675ull -> 0x05329eca8b44a2ecull; final 0x88f868b2637805ecull -> 0x58a481d75ef5c17cull
//   Random08/0/0: boundary 0xeea57cda5350bb04ull -> 0x940251d9fc1847a8ull; final 0x88f868b2637805ecull -> 0x58a481d75ef5c17cull
//   Random08/1/1: boundary 0xd797b030f1d2f01eull -> 0x8f792d51d286e4caull; rows 0x41b80b51926bd33eull -> 0xe4faba20ecef9864ull
//   Random08/1/0: boundary 0xd797b030f1d2f01eull -> 0x8f792d51d286e4caull
//   Random10/0/1: boundary 0xb564a90c13cde858ull -> 0x43507c7025af0a6full; rows 0x0b6dc08fd115fe0aull -> 0xe11899f309400695ull; final 0xb08edbbce30e6189ull -> 0x05050a7f6f43f8deull
//   Random10/0/0: boundary 0xb564a90c13cde858ull -> 0x43507c7025af0a6full; final 0xb08edbbce30e6189ull -> 0x05050a7f6f43f8deull
//   Random10/1/1: boundary 0xfe6e546d4d6d57a3ull -> 0x078823e295aa1e5aull; rows 0x3e2f50c0d5e7339full -> 0x074d774449e4001eull; final 0x71c635959f1365eeull -> 0x14c1017cb42c82adull
//   Random10/1/0: boundary 0xfe6e546d4d6d57a3ull -> 0x078823e295aa1e5aull; final 0x71c635959f1365eeull -> 0x14c1017cb42c82adull
//   Random11/1/1: boundary 0x3812719fa8195320ull -> 0x8e46e1ef7751abeeull; rows 0xeac4605f7e20f62aull -> 0x7edce871e6834062ull; final 0x2e6025586772f3c4ull -> 0xfc8d53a8d4020ceeull
//   Random11/1/0: boundary 0x3812719fa8195320ull -> 0x8e46e1ef7751abeeull; final 0x2e6025586772f3c4ull -> 0xfc8d53a8d4020ceeull
//   Random13/0/1: boundary 0x925f08aa970fd4d1ull -> 0xa86dd8023f9dfc7full; rows 0xb5423ffc76e2442aull -> 0x39207687f52009f5ull; final 0x6700d4ad6da7f598ull -> 0xbeb50a875a54f142ull
//   Random13/0/0: boundary 0x925f08aa970fd4d1ull -> 0xa86dd8023f9dfc7full; final 0x6700d4ad6da7f598ull -> 0xbeb50a875a54f142ull
//   Random13/1/1: boundary 0x208d9b6671c1a676ull -> 0xdcc52e873a9194c5ull; rows 0xf16f31eb6a3e9cb5ull -> 0x9c210c2c89c8ff5bull
//   Random13/1/0: boundary 0x208d9b6671c1a676ull -> 0xdcc52e873a9194c5ull
//   Random15/0/1: boundary 0x5716fadc8c4b0d5bull -> 0x51567fd50a48fee9ull; rows 0x68620b60c6c34a86ull -> 0x058a59750f5c2edaull
//   Random15/0/0: boundary 0x5716fadc8c4b0d5bull -> 0x51567fd50a48fee9ull
//   Random15/1/1: boundary 0xb23d0b67238fd1e7ull -> 0xef7fdd2fa0e6a69cull; rows 0xcedba8eab255eaafull -> 0x1f7c484904cf76a3ull; final 0x368f2569225769bfull -> 0x2bfb1d08fb552fb9ull
//   Random15/1/0: boundary 0xb23d0b67238fd1e7ull -> 0xef7fdd2fa0e6a69cull; final 0x368f2569225769bfull -> 0x2bfb1d08fb552fb9ull
//   Random18/0/1: boundary 0xe23600f528bcdd7bull -> 0xf2e21fb21175ff16ull; rows 0xebd5ab75ab65addeull -> 0x8f91d573e0c6257cull; final 0xe325154611af7d9full -> 0x6da1d912cf25ecc7ull
//   Random18/0/0: boundary 0xe23600f528bcdd7bull -> 0xf2e21fb21175ff16ull; final 0xe325154611af7d9full -> 0x6da1d912cf25ecc7ull
//   Random20/0/1: boundary 0x240069001bcbada3ull -> 0x7129359fdae8391bull; rows 0x213f6b3cc7fb7912ull -> 0x8d4b2fa5d20fbc3eull; final 0x330197a267ccc229ull -> 0x6dcb4a3e435ba6e4ull
//   Random20/0/0: boundary 0x240069001bcbada3ull -> 0x7129359fdae8391bull; final 0x330197a267ccc229ull -> 0x6dcb4a3e435ba6e4ull
//   Random20/1/1: boundary 0xc31c3a969214a2c4ull -> 0xe2b19769791734a2ull; rows 0xd448e6522f1d5b65ull -> 0x9afc74209747e37bull
//   Random20/1/0: boundary 0xc31c3a969214a2c4ull -> 0xe2b19769791734a2ull
//   Random21/0/1: boundary 0x2650b37073d95820ull -> 0xafadb761afcc4cddull; rows 0x0910aa3a301640a8ull -> 0x81e0f928e01ffa95ull; final 0x473fbafaa3ef43e4ull -> 0x8b2e49ad4319212eull
//   Random21/0/0: boundary 0x2650b37073d95820ull -> 0xafadb761afcc4cddull; final 0x473fbafaa3ef43e4ull -> 0x8b2e49ad4319212eull
//   Random21/1/1: boundary 0x6f8f15c5a8b2e857ull -> 0x37d4b58e95ac4896ull; rows 0x0de50cd113ebf7abull -> 0xd17c057281827be5ull
//   Random21/1/0: boundary 0x6f8f15c5a8b2e857ull -> 0x37d4b58e95ac4896ull
//   Random22/0/1: boundary 0xe23be045f9a8abe6ull -> 0x5dfb44cfc3fa35a6ull; rows 0x8679c8d0972904a7ull -> 0x2198153265e4d6d8ull
//   Random22/0/0: boundary 0xe23be045f9a8abe6ull -> 0x5dfb44cfc3fa35a6ull
//   Random22/1/1: boundary 0x25eb6809c245abe1ull -> 0x26a6ded9a33ac9c7ull; rows 0xb4c0825d0260f461ull -> 0x32843b4165ed0d65ull; final 0x2e15840b8b10ee7eull -> 0xc108274da5752719ull
//   Random22/1/0: boundary 0x25eb6809c245abe1ull -> 0x26a6ded9a33ac9c7ull; final 0x2e15840b8b10ee7eull -> 0xc108274da5752719ull
//   Random24/0/1: boundary 0x10955313a67b52caull -> 0x547d2e8b53c15debull; rows 0x00617e954b379daeull -> 0xad45cc9db359421dull; final 0xcf3fa51fbfa4ea2dull -> 0x2d25268ecca7ff93ull
//   Random24/0/0: boundary 0x10955313a67b52caull -> 0x547d2e8b53c15debull; final 0xcf3fa51fbfa4ea2dull -> 0x2d25268ecca7ff93ull
//   Random24/1/1: boundary 0xe2c892bee5269be4ull -> 0x2a7ede136d4862d9ull; rows 0xf232e9ac090d2ed4ull -> 0xccdca4ae67d9fc98ull; final 0xda5a2e35ccc1717dull -> 0xd12b86e200f3afc2ull
//   Random24/1/0: boundary 0xe2c892bee5269be4ull -> 0x2a7ede136d4862d9ull; final 0xda5a2e35ccc1717dull -> 0xd12b86e200f3afc2ull
//   Random26/0/1: boundary 0xd811ace52ecfe7f9ull -> 0x059cd95973056346ull; rows 0xa0b443d355db01ecull -> 0x84bc9696eadb0bbfull; final 0x8ca71da42a210e76ull -> 0x980627b1675b1efcull
//   Random26/0/0: boundary 0xd811ace52ecfe7f9ull -> 0x059cd95973056346ull; final 0x8ca71da42a210e76ull -> 0x980627b1675b1efcull
//   Random26/1/1: boundary 0x3c8cda44b51df504ull -> 0x0255fa624dfed493ull; rows 0x0621b353b516fc75ull -> 0x4aa6b978b4bb9995ull; final 0xfc6f4792a0dbc9ddull -> 0xa41a189bbd93190bull
//   Random26/1/0: boundary 0x3c8cda44b51df504ull -> 0x0255fa624dfed493ull; final 0xfc6f4792a0dbc9ddull -> 0xa41a189bbd93190bull
//   Random27/0/1: boundary 0xd129482ad0f78521ull -> 0x7eb9ce984b56586cull; rows 0xd841a947af8d8c5bull -> 0x1769e70c36959215ull; final 0x5d34c684aa5301e2ull -> 0x11c88e4bb89b615full
//   Random27/0/0: boundary 0xd129482ad0f78521ull -> 0x7eb9ce984b56586cull; final 0x5d34c684aa5301e2ull -> 0x11c88e4bb89b615full
//   Random27/1/1: boundary 0xe654b5dc971ce9e4ull -> 0x4bc4e65f6de46606ull; rows 0xbdecb995e70b2952ull -> 0x0e9065156ad84593ull; final 0x0ea37f757d7a4501ull -> 0xa74668b564b145f4ull
//   Random27/1/0: boundary 0xe654b5dc971ce9e4ull -> 0x4bc4e65f6de46606ull; final 0x0ea37f757d7a4501ull -> 0xa74668b564b145f4ull
//   Random31/0/1: boundary 0x2f48a67f2d7f7aafull -> 0x1003f1ca9d62740full; rows 0xde560fce49effa1dull -> 0x5c48e4c1bfa57985ull; final 0xcebcd23dca304ebaull -> 0xc1eb7c94186e233bull
//   Random31/0/0: boundary 0x2f48a67f2d7f7aafull -> 0x1003f1ca9d62740full; final 0xcebcd23dca304ebaull -> 0xc1eb7c94186e233bull
//   Random31/1/1: boundary 0xd96c881a3927f935ull -> 0xe52214dfd2bcc0ccull; rows 0x5d858d37d39812bcull -> 0xbe7a3e7d201789eeull
//   Random31/1/0: boundary 0xd96c881a3927f935ull -> 0xe52214dfd2bcc0ccull
//   Random33/0/1: boundary 0x3800188d78bf38d1ull -> 0xa5d5f0be4a174ee0ull; rows 0xd9e3121713edfa7cull -> 0x946aee715f170460ull; final 0xdcdc0acfec99025eull -> 0x13b97ad10aa2a75full
//   Random33/0/0: boundary 0x3800188d78bf38d1ull -> 0xa5d5f0be4a174ee0ull; final 0xdcdc0acfec99025eull -> 0x13b97ad10aa2a75full
//   Random33/1/1: boundary 0x02f7237eeebc6e8eull -> 0x6d63842ccde05cf6ull; rows 0x127cd64c5eb937b5ull -> 0x538032f14405b847ull
//   Random33/1/0: boundary 0x02f7237eeebc6e8eull -> 0x6d63842ccde05cf6ull
//   Random35/0/1: boundary 0x7f66b48075be86e0ull -> 0x9cb5b0a5def223b9ull; rows 0x2b733b1f98259c66ull -> 0x33f31b56f2e5e7eeull; final 0x8aa2580a37361d78ull -> 0x7f45160be4b532e0ull
//   Random35/0/0: boundary 0x7f66b48075be86e0ull -> 0x9cb5b0a5def223b9ull; final 0x8aa2580a37361d78ull -> 0x7f45160be4b532e0ull
//   Random35/1/1: boundary 0xab532904d5ee771cull -> 0x3da4a7074c44ca84ull; rows 0x7c24fd8660f9e971ull -> 0x7c4219c074c408a9ull; final 0xe3b1d10f77652252ull -> 0xc172861c22c157e4ull
//   Random35/1/0: boundary 0xab532904d5ee771cull -> 0x3da4a7074c44ca84ull; final 0xe3b1d10f77652252ull -> 0xc172861c22c157e4ull
//   Random36/0/1: boundary 0xa88ba3e2cf6d5a61ull -> 0x31a11ede5003bbbbull; rows 0x5a53d43688153af9ull -> 0x9cd436ebeb263f3aull; final 0x3eff2b11a8feff91ull -> 0xa9546e23fecd6770ull
//   Random36/0/0: boundary 0xa88ba3e2cf6d5a61ull -> 0x31a11ede5003bbbbull; final 0x3eff2b11a8feff91ull -> 0xa9546e23fecd6770ull
//   Random36/1/1: boundary 0x0295357029345943ull -> 0xa1d744b27afae188ull; rows 0x75045cc6617d2c6full -> 0xde0e62f88b145437ull; final 0x72a0bcaba87a9a73ull -> 0xbe151812dcc138beull
//   Random36/1/0: boundary 0x0295357029345943ull -> 0xa1d744b27afae188ull; final 0x72a0bcaba87a9a73ull -> 0xbe151812dcc138beull
//   Random38/0/1: boundary 0xd77b31ee6a5f0d3dull -> 0x6d9025b5cc19eae3ull; rows 0x6bf2b9d6db115b6aull -> 0x8c8ed908f07f4a43ull; final 0x15199290c0825656ull -> 0x19d253ed4d87496cull
//   Random38/0/0: boundary 0xd77b31ee6a5f0d3dull -> 0x6d9025b5cc19eae3ull; final 0x15199290c0825656ull -> 0x19d253ed4d87496cull
//   Random38/1/1: boundary 0xd8d4999529bd4698ull -> 0x901689f14879fa92ull; rows 0xa7a929705335a6eaull -> 0xfd9d2b3590ae297bull; final 0x44d9b4717c2b74f9ull -> 0x2e7ba5256d8f738full
//   Random38/1/0: boundary 0xd8d4999529bd4698ull -> 0x901689f14879fa92ull; final 0x44d9b4717c2b74f9ull -> 0x2e7ba5256d8f738full
//   Random39/0/1: boundary 0x3c7109829604d779ull -> 0xc21be283ee23472cull; rows 0x6ca907bbf39fcc2eull -> 0xae74b0605e1e307bull
//   Random39/0/0: boundary 0x3c7109829604d779ull -> 0xc21be283ee23472cull
//   Random39/1/1: boundary 0x38efcf41a8bf31d7ull -> 0x70762b6b63161ef6ull; rows 0x5b21144661b2d54eull -> 0xb0c87605b9a7a140ull
//   Random39/1/0: boundary 0x38efcf41a8bf31d7ull -> 0x70762b6b63161ef6ull
//   Random42/0/1: boundary 0x3cb4ae7fd9b48f07ull -> 0x9173880eb691dc53ull; rows 0xd0b0aa6cde5345d3ull -> 0x43efd628f365cbadull; final 0x89aa51f9506b13c1ull -> 0xd0b08459abc51bf7ull
//   Random42/0/0: boundary 0x3cb4ae7fd9b48f07ull -> 0x9173880eb691dc53ull; final 0x89aa51f9506b13c1ull -> 0xd0b08459abc51bf7ull
//   Random42/1/1: boundary 0xbec67b6bcab320e8ull -> 0xbcddb4b358b50c4cull; rows 0xb82212e2d2983c2dull -> 0x413c691f4f4fd50full; final 0xfaa46e405b7f1967ull -> 0x66ef4c009ccb85f0ull
//   Random42/1/0: boundary 0xbec67b6bcab320e8ull -> 0xbcddb4b358b50c4cull; final 0xfaa46e405b7f1967ull -> 0x66ef4c009ccb85f0ull
//   Random43/0/1: boundary 0x0ef1f47045923638ull -> 0x2f3ce665257b740eull; rows 0xbfcd107676ac417aull -> 0x46e64aad86cdcfc5ull; final 0x7dc885057ff3ae16ull -> 0xa145a874e9f3b6cbull
//   Random43/0/0: boundary 0x0ef1f47045923638ull -> 0x2f3ce665257b740eull; final 0x7dc885057ff3ae16ull -> 0xa145a874e9f3b6cbull
//   Random43/1/1: boundary 0xfa436c851909ef62ull -> 0x1972980945f48fb2ull; rows 0xc52d7c033c01835bull -> 0x08e6fba957ca09e2ull; final 0xf0872b36f0c0478dull -> 0x22b7231fc68e7036ull
//   Random43/1/0: boundary 0xfa436c851909ef62ull -> 0x1972980945f48fb2ull; final 0xf0872b36f0c0478dull -> 0x22b7231fc68e7036ull
//   Random44/0/1: boundary 0x428e0523687f91bbull -> 0x26218306c50a6e9aull; rows 0xf093f4cb3b885975ull -> 0x00643aa994b8e3bdull; final 0x36a58af8445b0a33ull -> 0xca3da7b6fb9da968ull
//   Random44/0/0: boundary 0x428e0523687f91bbull -> 0x26218306c50a6e9aull; final 0x36a58af8445b0a33ull -> 0xca3da7b6fb9da968ull
//   Random44/1/1: boundary 0xfc8f7a8414d17cf7ull -> 0x22b7b15bf121d4a5ull; rows 0x0f9a6a6588e48ae1ull -> 0x0470d98b9dea358eull; final 0xb7c273b697699ff6ull -> 0x2a988cf4eece4123ull
//   Random44/1/0: boundary 0xfc8f7a8414d17cf7ull -> 0x22b7b15bf121d4a5ull; final 0xb7c273b697699ff6ull -> 0x2a988cf4eece4123ull
//   Random45/0/1: boundary 0xd320a226c9314fbeull -> 0xbcf622485b8343dfull; rows 0x18dea9ebb76ac827ull -> 0xba395bcb3696a8a7ull; final 0x39e9c0cee5d02cb2ull -> 0x7e8faadf85fe2805ull
//   Random45/0/0: boundary 0xd320a226c9314fbeull -> 0xbcf622485b8343dfull; final 0x39e9c0cee5d02cb2ull -> 0x7e8faadf85fe2805ull
//   Random45/1/1: boundary 0xba78b213363e7453ull -> 0xbe5fe3159d86e0cfull; rows 0x32c6f7cdce116f9dull -> 0x7fdcbc656d6928b0ull; final 0x5afa968b5efc152dull -> 0x2be21a27f036d41bull
//   Random45/1/0: boundary 0xba78b213363e7453ull -> 0xbe5fe3159d86e0cfull; final 0x5afa968b5efc152dull -> 0x2be21a27f036d41bull
//   Random48/0/1: boundary 0xa9cdc4fdbf2711f4ull -> 0x1d605fd446942e1eull; rows 0x626cd0f4b7c32e80ull -> 0xad2d1f5f1ec6eff2ull; final 0x6964de82cf42b764ull -> 0x78ecfaf2273e0f0dull
//   Random48/0/0: boundary 0xa9cdc4fdbf2711f4ull -> 0x1d605fd446942e1eull; final 0x6964de82cf42b764ull -> 0x78ecfaf2273e0f0dull
//   Random48/1/1: boundary 0x65ff21f3229cca95ull -> 0x8cfb96ec8a97eb1bull; rows 0x4e9b982f9ab665f5ull -> 0x151d1b2f00cbeffeull
//   Random48/1/0: boundary 0x65ff21f3229cca95ull -> 0x8cfb96ec8a97eb1bull
// expectation corrected (#1265 level fill, 60 of 276 rows, every one with the magnifier), because an entry stop or limit that a later bar-magnifier sample of the bar crosses now fills at its level, not at that sample's price (measured on TradingView with owned scripts, 2026-12-05). Harvested on 9775b931:
//   PendingParent/1/1: boundary 0xf133e83977dd3222ull -> 0xf91414c27f145be6ull; rows 0x9a8deb83b0c2a09bull -> 0xb4043b8bb72337f6ull; final 0xfeb7b5f5c54a64fbull -> 0x3b492ce026d81a44ull
//   PendingParent/1/0: boundary 0xf133e83977dd3222ull -> 0xf91414c27f145be6ull; final 0xfeb7b5f5c54a64fbull -> 0x3b492ce026d81a44ull
//   Random02/1/1: boundary 0x0f1d62d794787c2eull -> 0x283e9a3fa61d7b8aull; rows 0xc4296bfe7291e5b5ull -> 0xb085365d6e69209eull; trades 0xc1133867b1ca24ecull -> 0x415e15ff5812aebdull; final 0x1eea330e9e4511caull -> 0x5a3f386a5714bd12ull
//   Random02/1/0: boundary 0x0f1d62d794787c2eull -> 0x283e9a3fa61d7b8aull; trades 0xc1133867b1ca24ecull -> 0x415e15ff5812aebdull; final 0x1eea330e9e4511caull -> 0x5a3f386a5714bd12ull
//   Random03/1/1: boundary 0x837e865f86abe2bdull -> 0xd2a49aa235dbd7f3ull; rows 0x5b1a520f347c88d3ull -> 0xd8a6497e24cee02dull; trades 0x80ca2343fcd2c1d0ull -> 0x8ad8e8ad5e46f6acull; final 0x9154b7fe13151bddull -> 0x453cba533c87e0beull
//   Random03/1/0: boundary 0x837e865f86abe2bdull -> 0xd2a49aa235dbd7f3ull; trades 0x80ca2343fcd2c1d0ull -> 0x8ad8e8ad5e46f6acull; final 0x9154b7fe13151bddull -> 0x453cba533c87e0beull
//   Random06/1/1: boundary 0x1053de9305c9e2b2ull -> 0xddf70039557aedf2ull; rows 0xe88d69dea1984148ull -> 0x59e06506446f8ad6ull; trades 0xc558d6097c848feeull -> 0x9b39b4ca32605ce2ull; final 0x9ab8fc6cd51ef732ull -> 0xcdf3a1f59cce8750ull
//   Random06/1/0: boundary 0x1053de9305c9e2b2ull -> 0xddf70039557aedf2ull; trades 0xc558d6097c848feeull -> 0x9b39b4ca32605ce2ull; final 0x9ab8fc6cd51ef732ull -> 0xcdf3a1f59cce8750ull
//   Random07/1/1: boundary 0x6d81274c2ebccb3cull -> 0xbc725ad9cc1aaad5ull; rows 0x2e5e70480b678127ull -> 0xf7d609a943eeb3d0ull; trades 0x9cbc1f07c0648d08ull -> 0xafe8bad5c72719ebull; final 0xfffd217b5dd07e8full -> 0xfcd1ddcdde12ddd8ull
//   Random07/1/0: boundary 0x6d81274c2ebccb3cull -> 0xbc725ad9cc1aaad5ull; trades 0x9cbc1f07c0648d08ull -> 0xafe8bad5c72719ebull; final 0xfffd217b5dd07e8full -> 0xfcd1ddcdde12ddd8ull
//   Random08/1/1: boundary 0xe4413bb0cac65997ull -> 0x03caac824030b7e8ull; rows 0xe296ee346a01dff9ull -> 0x30561a4528e101b0ull; trades 0xe0c0cf797b6f9949ull -> 0x6c38848f492c8992ull; final 0x46c196dc368d5706ull -> 0xdfb4180d9c2460fdull
//   Random08/1/0: boundary 0xe4413bb0cac65997ull -> 0x03caac824030b7e8ull; trades 0xe0c0cf797b6f9949ull -> 0x6c38848f492c8992ull; final 0x46c196dc368d5706ull -> 0xdfb4180d9c2460fdull
//   Random10/1/1: boundary 0x8ff9ffe7808a6d94ull -> 0xefd66091f83070deull; rows 0x91943240f91943c2ull -> 0x141d3c78435921fcull; trades 0xa667e09df682704cull -> 0xe072465c0bda70cbull; final 0x5e3e89386e10e995ull -> 0xffe778e18bc58f0dull
//   Random10/1/0: boundary 0x8ff9ffe7808a6d94ull -> 0xefd66091f83070deull; trades 0xa667e09df682704cull -> 0xe072465c0bda70cbull; final 0x5e3e89386e10e995ull -> 0xffe778e18bc58f0dull
//   Random12/1/1: boundary 0x9d46926860a8a95full -> 0x42712b5dcaa41115ull; rows 0x4a63ef7e5ae77ac1ull -> 0x81c5db3061ce9ba3ull; trades 0x2394d6bd748fc288ull -> 0xb1c5070ce6574a06ull; final 0x0cf11c8fa75447f8ull -> 0xfbb73187d2ccc5e8ull
//   Random12/1/0: boundary 0x9d46926860a8a95full -> 0x42712b5dcaa41115ull; trades 0x2394d6bd748fc288ull -> 0xb1c5070ce6574a06ull; final 0x0cf11c8fa75447f8ull -> 0xfbb73187d2ccc5e8ull
//   Random14/1/1: boundary 0x29185ebf4923d2a5ull -> 0x4b6ca0b500775f29ull; rows 0xd27360fbc4207ffaull -> 0x30fff17d4d3b61f7ull; trades 0xbec287230f684e1dull -> 0x879027b016ec23fcull; final 0x5cd5decdcf03daa9ull -> 0x8b2625b02eb7c5c1ull
//   Random14/1/0: boundary 0x29185ebf4923d2a5ull -> 0x4b6ca0b500775f29ull; trades 0xbec287230f684e1dull -> 0x879027b016ec23fcull; final 0x5cd5decdcf03daa9ull -> 0x8b2625b02eb7c5c1ull
//   Random15/1/1: boundary 0x5c4e82a358072f8eull -> 0x55bbc47eea40ab79ull; rows 0x015805e6dd4a8f68ull -> 0x48afc0197601bf4cull; trades 0x3f7f233e3753e7a4ull -> 0x88c7a51738c610b6ull; final 0x690596e1de5b30a6ull -> 0x0ca3c87c96554275ull
//   Random15/1/0: boundary 0x5c4e82a358072f8eull -> 0x55bbc47eea40ab79ull; trades 0x3f7f233e3753e7a4ull -> 0x88c7a51738c610b6ull; final 0x690596e1de5b30a6ull -> 0x0ca3c87c96554275ull
//   Random17/1/1: boundary 0x1b6f03964513efeaull -> 0x3b973e89c02c339cull; rows 0x8f7d63e1df3e4958ull -> 0xe7a8ead853fc996dull; trades 0x5814b347681cd974ull -> 0xf3e62779123d7565ull; final 0x043c8999558fd2a6ull -> 0x878839dae216fabfull; boundary_count 50 -> 49; trade_count 2 -> 1
//   Random17/1/0: boundary 0x1b6f03964513efeaull -> 0x3b973e89c02c339cull; trades 0x5814b347681cd974ull -> 0xf3e62779123d7565ull; final 0x043c8999558fd2a6ull -> 0x878839dae216fabfull; boundary_count 50 -> 49; trade_count 2 -> 1
//   Random19/1/1: boundary 0xbc6d6e189aea71e2ull -> 0xd1bc1389d21791efull; rows 0x8e4ffbb4ce6796e9ull -> 0x33ae68bd1b810a81ull; trades 0xfc6798fec1de6897ull -> 0x558e746263f57210ull; final 0xc41824cccb4c934bull -> 0x0a80ec0bfbdd9758ull
//   Random19/1/0: boundary 0xbc6d6e189aea71e2ull -> 0xd1bc1389d21791efull; trades 0xfc6798fec1de6897ull -> 0x558e746263f57210ull; final 0xc41824cccb4c934bull -> 0x0a80ec0bfbdd9758ull
//   Random20/1/1: boundary 0x676e7b93b68b2abaull -> 0xd6b3bb401331d72dull; rows 0xadc01fe3c97c8835ull -> 0x070c179e670b2524ull; trades 0x4d4d1c29dbd12e9bull -> 0x80ae377c7dba0900ull; final 0x41fb5c9efcd3fc61ull -> 0x7604eb1e5f48ade4ull
//   Random20/1/0: boundary 0x676e7b93b68b2abaull -> 0xd6b3bb401331d72dull; trades 0x4d4d1c29dbd12e9bull -> 0x80ae377c7dba0900ull; final 0x41fb5c9efcd3fc61ull -> 0x7604eb1e5f48ade4ull
//   Random21/1/1: boundary 0xbb7782abd6abf8c7ull -> 0x82865492eeaa624eull; rows 0x9ef451d18b339f8aull -> 0x1d5b5044f46a75aaull; trades 0x11de8034b64362ccull -> 0x6fea68624a5971ccull; final 0x64f24fde76766b3full -> 0x71a1143ce9475ecbull
//   Random21/1/0: boundary 0xbb7782abd6abf8c7ull -> 0x82865492eeaa624eull; trades 0x11de8034b64362ccull -> 0x6fea68624a5971ccull; final 0x64f24fde76766b3full -> 0x71a1143ce9475ecbull
//   Random22/1/1: boundary 0xb155384ec98d7bd6ull -> 0x1694a6d5a4807528ull; rows 0x739a85ef92c9b2abull -> 0x08201d50760b95b0ull; trades 0xc2307bf398f7bc0aull -> 0x10a96e2390fa0534ull; final 0xde25579041514b5eull -> 0xec7d5784324db119ull
//   Random22/1/0: boundary 0xb155384ec98d7bd6ull -> 0x1694a6d5a4807528ull; trades 0xc2307bf398f7bc0aull -> 0x10a96e2390fa0534ull; final 0xde25579041514b5eull -> 0xec7d5784324db119ull
//   Random24/1/1: boundary 0x865fb202626fc5cbull -> 0x7de8a9a1ba026269ull; rows 0x3297d39215a0c420ull -> 0xf0b70cb63f21d25eull; trades 0x5971bdf0158339a3ull -> 0xcdafd09a1c076093ull; final 0xe269437ec18f7b3bull -> 0xde0d7fee36b30f2aull
//   Random24/1/0: boundary 0x865fb202626fc5cbull -> 0x7de8a9a1ba026269ull; trades 0x5971bdf0158339a3ull -> 0xcdafd09a1c076093ull; final 0xe269437ec18f7b3bull -> 0xde0d7fee36b30f2aull
//   Random26/1/1: boundary 0x9b1fcc6e090432d0ull -> 0xcb02d86667dcd1bfull; rows 0x95989f2fc4e2e023ull -> 0x42df94c793aca6c3ull; trades 0xc8a8ad2df2f70a7dull -> 0x5677e7c18b2b7f5dull; final 0x220590273eb13452ull -> 0xc11c5b4d8228a46cull
//   Random26/1/0: boundary 0x9b1fcc6e090432d0ull -> 0xcb02d86667dcd1bfull; trades 0xc8a8ad2df2f70a7dull -> 0x5677e7c18b2b7f5dull; final 0x220590273eb13452ull -> 0xc11c5b4d8228a46cull
//   Random27/1/1: boundary 0xf5af597ab190665bull -> 0x51ef9b22be862a57ull; rows 0x6f0a22dffa9f977aull -> 0xbd3a8cb88162156bull; trades 0x55ed4a12906153b7ull -> 0xd3688d6b0207e217ull; final 0xe78b84479af09d67ull -> 0xe71505becaac47bfull
//   Random27/1/0: boundary 0xf5af597ab190665bull -> 0x51ef9b22be862a57ull; trades 0x55ed4a12906153b7ull -> 0xd3688d6b0207e217ull; final 0xe78b84479af09d67ull -> 0xe71505becaac47bfull
//   Random28/1/1: boundary 0x9e4be055ce85abb5ull -> 0x56fafb04db182c4aull; rows 0xa2f9206851037530ull -> 0xae9dbd4b7728978eull; trades 0x6b70540c8d0548b9ull -> 0x8f443e3d6a9a42eeull; final 0x8d33c6454be3bed1ull -> 0x4311b649a42f5eaaull
//   Random28/1/0: boundary 0x9e4be055ce85abb5ull -> 0x56fafb04db182c4aull; trades 0x6b70540c8d0548b9ull -> 0x8f443e3d6a9a42eeull; final 0x8d33c6454be3bed1ull -> 0x4311b649a42f5eaaull
//   Random31/1/1: boundary 0x53ed1cb605007198ull -> 0x3d49e9a2f2c74014ull; rows 0xe8a9befdd18d6143ull -> 0xda6073293d8295b8ull; trades 0x8c37748560d43fbcull -> 0x9699173d7f3da1dfull; final 0xaa6a277bbada5ae8ull -> 0xe6518f6678cfc624ull
//   Random31/1/0: boundary 0x53ed1cb605007198ull -> 0x3d49e9a2f2c74014ull; trades 0x8c37748560d43fbcull -> 0x9699173d7f3da1dfull; final 0xaa6a277bbada5ae8ull -> 0xe6518f6678cfc624ull
//   Random33/1/1: boundary 0xd07017ab7e82a6b6ull -> 0xb606e90fbab6523dull; rows 0xd2698011330f926eull -> 0x4d9abc7db5bffd82ull; trades 0xefdda9606ab941e1ull -> 0x21d4eb1d598303c7ull; final 0xf7f32ac514ea5539ull -> 0x4e7f463eabb9a202ull
//   Random33/1/0: boundary 0xd07017ab7e82a6b6ull -> 0xb606e90fbab6523dull; trades 0xefdda9606ab941e1ull -> 0x21d4eb1d598303c7ull; final 0xf7f32ac514ea5539ull -> 0x4e7f463eabb9a202ull
//   Random36/1/1: boundary 0xe7b67ac2055416c0ull -> 0xe42de9f06dc701a4ull; rows 0xee6f80cee517bc98ull -> 0xa1d575b01e58f380ull; trades 0x43b4b18823990556ull -> 0xf40259ffdcc3ce8cull; final 0x5da93dae12b423a2ull -> 0x0711f1180f4d168cull
//   Random36/1/0: boundary 0xe7b67ac2055416c0ull -> 0xe42de9f06dc701a4ull; trades 0x43b4b18823990556ull -> 0xf40259ffdcc3ce8cull; final 0x5da93dae12b423a2ull -> 0x0711f1180f4d168cull
//   Random38/1/1: boundary 0x3b4ea21dbe6bdbe4ull -> 0x536a765fa1818399ull; rows 0xe376f27c8e137de9ull -> 0xda1660acb98683d7ull; trades 0x1078dcc02e5a14b5ull -> 0x4ed413fc5eea0530ull; final 0xac95184cb8af02e7ull -> 0x3ce0d5a838a925b7ull
//   Random38/1/0: boundary 0x3b4ea21dbe6bdbe4ull -> 0x536a765fa1818399ull; trades 0x1078dcc02e5a14b5ull -> 0x4ed413fc5eea0530ull; final 0xac95184cb8af02e7ull -> 0x3ce0d5a838a925b7ull
//   Random39/1/1: boundary 0x9ea0cce2dba85c05ull -> 0x41355f25ac2a5971ull; rows 0x518228cee780597full -> 0x8a0865b595574f6cull; trades 0xeea051f0749b0428ull -> 0x5d7e93c6c5619486ull; final 0xfe62f4616d9ffc7cull -> 0xb26fdfe0e30d16ffull
//   Random39/1/0: boundary 0x9ea0cce2dba85c05ull -> 0x41355f25ac2a5971ull; trades 0xeea051f0749b0428ull -> 0x5d7e93c6c5619486ull; final 0xfe62f4616d9ffc7cull -> 0xb26fdfe0e30d16ffull
//   Random40/1/1: boundary 0x13a32edfa479ad69ull -> 0x68729a1267ef6af3ull; rows 0x01549a912890aa8full -> 0x953dfcc7a685b4d8ull; trades 0x0c92b306884a6d08ull -> 0x076dbb882284bf79ull; final 0xe5c78d5f5265d4d4ull -> 0xb188767bb9686c1cull
//   Random40/1/0: boundary 0x13a32edfa479ad69ull -> 0x68729a1267ef6af3ull; trades 0x0c92b306884a6d08ull -> 0x076dbb882284bf79ull; final 0xe5c78d5f5265d4d4ull -> 0xb188767bb9686c1cull
//   Random42/1/1: boundary 0xc17207a9850728aaull -> 0x9bf09ce4c55575f3ull; rows 0x351640ead63969f9ull -> 0xbc9a0f81625c57f6ull; trades 0xe5494a46eb060555ull -> 0x94996084afe2c9caull; final 0x2b3ac54148d62bd9ull -> 0x425f2ffcb0b423efull
//   Random42/1/0: boundary 0xc17207a9850728aaull -> 0x9bf09ce4c55575f3ull; trades 0xe5494a46eb060555ull -> 0x94996084afe2c9caull; final 0x2b3ac54148d62bd9ull -> 0x425f2ffcb0b423efull
//   Random44/1/1: boundary 0xa07cd360acb73112ull -> 0x53b1acdedd940172ull; rows 0x188f60dc58c396d3ull -> 0xb22eb6fecf5759e5ull; trades 0x3d79b893b246948eull -> 0xc04abaf4d79038d7ull; final 0xb85656452c7e0388ull -> 0x094f0d82ca4397f6ull
//   Random44/1/0: boundary 0xa07cd360acb73112ull -> 0x53b1acdedd940172ull; trades 0x3d79b893b246948eull -> 0xc04abaf4d79038d7ull; final 0xb85656452c7e0388ull -> 0x094f0d82ca4397f6ull
//   Random45/1/1: boundary 0x07bc16d9b8e9d56bull -> 0xc9ccc38ea0135d84ull; rows 0xc29dc4677c5ea8daull -> 0xfcbdfdbf04b38162ull; trades 0xc94252e278b94819ull -> 0xa69c6bb4ecdd85e9ull; final 0x14b203c9e5899698ull -> 0xe6a9bf103b42863aull
//   Random45/1/0: boundary 0x07bc16d9b8e9d56bull -> 0xc9ccc38ea0135d84ull; trades 0xc94252e278b94819ull -> 0xa69c6bb4ecdd85e9ull; final 0x14b203c9e5899698ull -> 0xe6a9bf103b42863aull
//   Random47/1/1: boundary 0xf8cac0fab8fb99b8ull -> 0x7214e0aa4859d381ull; rows 0xeff14b467dca0a9cull -> 0xf36be366cdda4384ull; trades 0xd71728e8746a5845ull -> 0x92b4711488155368ull; final 0xac8833b42e638177ull -> 0xcd73d0fa02922140ull
//   Random47/1/0: boundary 0xf8cac0fab8fb99b8ull -> 0x7214e0aa4859d381ull; trades 0xd71728e8746a5845ull -> 0x92b4711488155368ull; final 0xac8833b42e638177ull -> 0xcd73d0fa02922140ull
//   Random48/1/1: boundary 0xf624e87935e4121full -> 0x94cfd353232fa3efull; rows 0xfb27e38c58450191ull -> 0x7ebf9a25b175252bull; trades 0x5386898595fcb912ull -> 0x8b53eb372127c9fbull; final 0xb4848f168d9681adull -> 0xb2108f21c89b82baull
//   Random48/1/0: boundary 0xf624e87935e4121full -> 0x94cfd353232fa3efull; trades 0x5386898595fcb912ull -> 0x8b53eb372127c9fbull; final 0xb4848f168d9681adull -> 0xb2108f21c89b82baull
// expectation corrected (#1271 intraday loss cap, 8 of 276 rows), because these runs set an intraday loss limit, whose day base is now the previous close and, with the magnifier, whose fill is the point on the bar's path where the loss first passes the limit; they move without the level fill too. Harvested on 9775b931:
//   Random05/1/1: boundary 0x6562d991af526476ull -> 0x152c845c58351e60ull; rows 0x63ad7f98d0a534d3ull -> 0x0fd12d24223905e1ull; trades 0xc83a1288cfd7ee4dull -> 0xf91857e72781f5aeull; final 0x18948c466bd6251dull -> 0x1fec485e18f9c998ull; boundary_count 66 -> 58; trade_count 10 -> 3
//   Random05/1/0: boundary 0x6562d991af526476ull -> 0x152c845c58351e60ull; trades 0xc83a1288cfd7ee4dull -> 0xf91857e72781f5aeull; final 0x18948c466bd6251dull -> 0x1fec485e18f9c998ull; boundary_count 66 -> 58; trade_count 10 -> 3
//   Random11/1/1: boundary 0x295e4b9249e2bc46ull -> 0xafdbd391f28e0ecfull; rows 0x4d991bb29f79a33cull -> 0xf8d9045f7249b8a3ull; trades 0x7fba9d3a3fc175c8ull -> 0x304dc49cb031a8fdull; final 0x36881c9a16f20664ull -> 0xdb3cce22e43cdd40ull; trade_count 8 -> 3
//   Random11/1/0: boundary 0x295e4b9249e2bc46ull -> 0xafdbd391f28e0ecfull; trades 0x7fba9d3a3fc175c8ull -> 0x304dc49cb031a8fdull; final 0x36881c9a16f20664ull -> 0xdb3cce22e43cdd40ull; trade_count 8 -> 3
//   Random34/0/1: boundary 0x25ac8d50eccb83a4ull -> 0x4ebebfa78d2bdfedull; rows 0x9df6b2e60837aae7ull -> 0x29f62937715157ffull
//   Random34/0/0: boundary 0x25ac8d50eccb83a4ull -> 0x4ebebfa78d2bdfedull
//   Random34/1/1: boundary 0xd3498d9389d2753full -> 0x69226889d91e217cull; rows 0x140a06fa3ad94bc4ull -> 0xce5ae9eaa7c22badull; trades 0xa788aa75c6b931e3ull -> 0x81535eb933e496e7ull; final 0xd36cc82f4403952cull -> 0x6ddc7de87e8ca91cull; trade_count 2 -> 1
//   Random34/1/0: boundary 0xd3498d9389d2753full -> 0x69226889d91e217cull; trades 0xa788aa75c6b931e3ull -> 0x81535eb933e496e7ull; final 0xd36cc82f4403952cull -> 0x6ddc7de87e8ca91cull; trade_count 2 -> 1
// Quiet-bar gates: the values tests/test_adapter_quiet_bar.cpp pins, one
// row per run of its battery (scenario, magnifier, recording; the digests
// of the source folds, the recorded rows and the trades; the final
// broker-state hash; the three counts). Harvested on the base tree: see
// the provenance note in the test. Generated -- never edit a row by hand.
// expectation corrected (408 values), because v19's broker-state hash folds the closed rows as their count and a running digest, each row once when it is final (pineforge-broker-state/v19); this host projects one fixed execution hash, so the continuation does not enter; the source-fold digest (boundary), the trade digest and the three counts did not move; re-harvested the same way on the closed-row hashing integration tree; the closed-row hashing commit (6211dc94) gives the same rows:
//   Quiet/0/1: rows 0xea4df9335a7c1f58ull -> 0xc8c5fef2737653d1ull, final_hash 0x0b62c904f7e3555aull -> 0x7fcbc2aeb4710017ull
//   Quiet/0/0: final_hash 0x0b62c904f7e3555aull -> 0x7fcbc2aeb4710017ull
//   Quiet/1/1: rows 0x513640861f244867ull -> 0x0eb8899e312a2d42ull, final_hash 0xc7b4ff38f4496eb8ull -> 0x9f59de4478395359ull
//   Quiet/1/0: final_hash 0xc7b4ff38f4496eb8ull -> 0x9f59de4478395359ull
//   HoldLongFull/0/1: rows 0x90e1b6bf5792bdaaull -> 0x89fbfe880001bea0ull, final_hash 0x7e9d454a144f3a95ull -> 0x314185ce5f198ed2ull
//   HoldLongFull/0/0: final_hash 0x7e9d454a144f3a95ull -> 0x314185ce5f198ed2ull
//   HoldLongFull/1/1: rows 0xa78c8518960e3a59ull -> 0x66f6cddf7a5a74e4ull, final_hash 0xfeb697a1c69c0b40ull -> 0x2dc5bb26f3b04821ull
//   HoldLongFull/1/0: final_hash 0xfeb697a1c69c0b40ull -> 0x2dc5bb26f3b04821ull
//   MarginCalls/0/1: rows 0x00637db4e50a3104ull -> 0xb1909807bff1764eull, final_hash 0x2db1298d20178ae9ull -> 0x2b840c18dd39f1c6ull
//   MarginCalls/0/0: final_hash 0x2db1298d20178ae9ull -> 0x2b840c18dd39f1c6ull
//   MarginCalls/1/1: rows 0xf90993ab5541ea2dull -> 0x513f1874b2ab78d7ull, final_hash 0xd83db0ab094928f0ull -> 0x6c821aa201775ed6ull
//   MarginCalls/1/0: final_hash 0xd83db0ab094928f0ull -> 0x6c821aa201775ed6ull
//   MarginCallCycles/0/1: rows 0x3fbb7e165da4bdc5ull -> 0x7bba702b498455c7ull, final_hash 0x805fe394fd981ca2ull -> 0xcd53400b82e5c5efull
//   MarginCallCycles/0/0: final_hash 0x805fe394fd981ca2ull -> 0xcd53400b82e5c5efull
//   MarginCallCycles/1/1: rows 0x434c44be89d39708ull -> 0xc177930f1e113f4dull, final_hash 0x14b09fd079999504ull -> 0x0f82109b17bf1707ull
//   MarginCallCycles/1/0: final_hash 0x14b09fd079999504ull -> 0x0f82109b17bf1707ull
//   Bracket/0/1: rows 0xab0620553b734e09ull -> 0x9c39620356824df1ull, final_hash 0x791cb37890b21997ull -> 0x1bc18c13b13001d5ull
//   Bracket/0/0: final_hash 0x791cb37890b21997ull -> 0x1bc18c13b13001d5ull
//   Bracket/1/1: rows 0x4deba48affb88a0aull -> 0x90e62865c5f88613ull, final_hash 0x7ed4ee96ee8bbebfull -> 0xdf15239ff6e52b85ull
//   Bracket/1/0: final_hash 0x7ed4ee96ee8bbebfull -> 0xdf15239ff6e52b85ull
//   Trail/0/1: rows 0x022e76cf27917e0cull -> 0x3890234a486c20fbull, final_hash 0xe5996123d5a521e5ull -> 0x1fb783b27fc69cfbull
//   Trail/0/0: final_hash 0xe5996123d5a521e5ull -> 0x1fb783b27fc69cfbull
//   Trail/1/1: rows 0xd5514f8553d17c2full -> 0xc8b7a3b36dbb4168ull, final_hash 0xee0af0aca586d6a9ull -> 0xca5f22b6b913959full
//   Trail/1/0: final_hash 0xee0af0aca586d6a9ull -> 0xca5f22b6b913959full
//   DualStops/0/1: rows 0x165baea266cae574ull -> 0x9bf10a8ebe9e9b42ull, final_hash 0x4b8216e2174e96b0ull -> 0x73d3bc6580643304ull
//   DualStops/0/0: final_hash 0x4b8216e2174e96b0ull -> 0x73d3bc6580643304ull
//   DualStops/1/1: rows 0xa2af403e318938d9ull -> 0x67aeaafbaca21d10ull, final_hash 0xe84043c8519e1a85ull -> 0xa7092be33e24f8f9ull
//   DualStops/1/0: final_hash 0xe84043c8519e1a85ull -> 0xa7092be33e24f8f9ull
//   InvertedStops/0/1: rows 0x90e1fe437bb964feull -> 0x3c74297c14f57223ull, final_hash 0x445f7c1144843088ull -> 0x861579348f792fb6ull
//   InvertedStops/0/0: final_hash 0x445f7c1144843088ull -> 0x861579348f792fb6ull
//   InvertedStops/1/1: rows 0x9477b58873d5932bull -> 0xd1e2c12219d76eb9ull, final_hash 0x9d222165eeadfd46ull -> 0xc98f7ac165556e38ull
//   InvertedStops/1/0: final_hash 0x9d222165eeadfd46ull -> 0xc98f7ac165556e38ull
//   PendingParent/0/1: rows 0x4222c1b9229612c2ull -> 0x6830a53c32326397ull, final_hash 0x54bff082cce9c098ull -> 0xd90bc7468c38a9ebull
//   PendingParent/0/0: final_hash 0x54bff082cce9c098ull -> 0xd90bc7468c38a9ebull
//   PendingParent/1/1: rows 0x40b1cc26f908f3c4ull -> 0x8178bdae0e1a3f9eull, final_hash 0x793b9ef825ec7b91ull -> 0x885afddb8d023efeull
//   PendingParent/1/0: final_hash 0x793b9ef825ec7b91ull -> 0x885afddb8d023efeull
//   GappedAdd/0/1: rows 0xf17afbf0bfc2e53full -> 0xe5c0cb20f459db08ull, final_hash 0x0b8c160999783d58ull -> 0x9ebb2f3cb5791396ull
//   GappedAdd/0/0: final_hash 0x0b8c160999783d58ull -> 0x9ebb2f3cb5791396ull
//   GappedAdd/1/1: rows 0x344f2bc03b0699e8ull -> 0xf6ee5af1d423e76dull, final_hash 0x04ce0c77144482e4ull -> 0xf41267d4b469b3e6ull
//   GappedAdd/1/0: final_hash 0x04ce0c77144482e4ull -> 0xf41267d4b469b3e6ull
//   DeclinedReversal/0/1: rows 0x41721ace073af54bull -> 0xbcc27c75c81f9cfcull, final_hash 0x7a821a116903785eull -> 0x0bb474c848b2df55ull
//   DeclinedReversal/0/0: final_hash 0x7a821a116903785eull -> 0x0bb474c848b2df55ull
//   DeclinedReversal/1/1: rows 0xce425a04522d3bc6ull -> 0xacfeb029ac5b58a2ull, final_hash 0xb684293b032bada3ull -> 0x1bd3ca07887fcbe8ull
//   DeclinedReversal/1/0: final_hash 0xb684293b032bada3ull -> 0x1bd3ca07887fcbe8ull
//   CalcOnFills/0/1: rows 0x547d551fd82cdd96ull -> 0x1ee0e8388da66ecdull, final_hash 0x833a3008970dac64ull -> 0xe2dca494134c93f1ull
//   CalcOnFills/0/0: final_hash 0x833a3008970dac64ull -> 0xe2dca494134c93f1ull
//   CalcOnFills/1/1: rows 0xff46c0055c0f3775ull -> 0xbc525727c762e4f8ull, final_hash 0xeedd3de8ed3f6efcull -> 0x7089025bc0e91262ull
//   CalcOnFills/1/0: final_hash 0xeedd3de8ed3f6efcull -> 0x7089025bc0e91262ull
//   CloseOrders/0/1: rows 0xd980c44075211046ull -> 0xeec40b1fff0b8920ull, final_hash 0xf551752e37229525ull -> 0x51f605644deea034ull
//   CloseOrders/0/0: final_hash 0xf551752e37229525ull -> 0x51f605644deea034ull
//   CloseOrders/1/1: rows 0x07840a6e9a7f5b99ull -> 0x9a52f0861ef94044ull, final_hash 0xa7dc0ee1d8f63ae5ull -> 0x10c3b0649de953bdull
//   CloseOrders/1/0: final_hash 0xa7dc0ee1d8f63ae5ull -> 0x10c3b0649de953bdull
//   CloseOrdersSlipped/0/1: rows 0xf8d801b478d2ee6bull -> 0xa2a9e3378f4b155aull, final_hash 0xb60ea150c637b760ull -> 0x2bd4d450a501719bull
//   CloseOrdersSlipped/0/0: final_hash 0xb60ea150c637b760ull -> 0x2bd4d450a501719bull
//   CloseOrdersSlipped/1/1: rows 0x9edc9c935ba42ea2ull -> 0x21b19021bfd0becdull, final_hash 0xe211f55f1c3c56a9ull -> 0x4f7dc4d8f1ff659aull
//   CloseOrdersSlipped/1/0: final_hash 0xe211f55f1c3c56a9ull -> 0x4f7dc4d8f1ff659aull
//   IntradayLoss/0/1: rows 0x5c8b7b96536ac7e0ull -> 0x1b8d617a36ed7938ull, final_hash 0x9bb44a4474f50220ull -> 0x29b318c0c276f639ull
//   IntradayLoss/0/0: final_hash 0x9bb44a4474f50220ull -> 0x29b318c0c276f639ull
//   IntradayLoss/1/1: rows 0x873487e4bc793e60ull -> 0x3feb98e03c9470ccull, final_hash 0x68eb07249f217197ull -> 0x4c28e687b7134e5aull
//   IntradayLoss/1/0: final_hash 0x68eb07249f217197ull -> 0x4c28e687b7134e5aull
//   IntradayCapDeferred/0/1: rows 0x3c41bb59f8aeaf08ull -> 0x2866b495085da45bull, final_hash 0x2ab4f592b7e54ec5ull -> 0xbc0f1bf5934650b3ull
//   IntradayCapDeferred/0/0: final_hash 0x2ab4f592b7e54ec5ull -> 0xbc0f1bf5934650b3ull
//   IntradayCapDeferred/1/1: rows 0x86b429198e7f8838ull -> 0xcfeaab75eb875edbull, final_hash 0x361bcc44abda3734ull -> 0xe597a163bba24ba0ull
//   IntradayCapDeferred/1/0: final_hash 0x361bcc44abda3734ull -> 0xe597a163bba24ba0ull
//   PreopenSlice/0/1: rows 0x15782374f95480c4ull -> 0x8c551e84339a2da2ull, final_hash 0x3569c43fd4f4474dull -> 0x66bf7f75f3719669ull
//   PreopenSlice/0/0: final_hash 0x3569c43fd4f4474dull -> 0x66bf7f75f3719669ull
//   PreopenSlice/1/1: rows 0xeb790e7d457e72d6ull -> 0xe5284fbfbf5fd9baull, final_hash 0xe2a874cb86816ed8ull -> 0xc6aff12be76ec96cull
//   PreopenSlice/1/0: final_hash 0xe2a874cb86816ed8ull -> 0xc6aff12be76ec96cull
//   SameBarBatch/0/1: rows 0xa44529b44bad7b16ull -> 0xe0e239162893b61eull, final_hash 0x8f22f0e3056201ceull -> 0x6e0321e00827705bull
//   SameBarBatch/0/0: final_hash 0x8f22f0e3056201ceull -> 0x6e0321e00827705bull
//   SameBarBatch/1/1: rows 0x79394abcc220f7dfull -> 0xbc52a698e423cf9full, final_hash 0x761d91b347bb13beull -> 0x0cf044723f142dabull
//   SameBarBatch/1/0: final_hash 0x761d91b347bb13beull -> 0x0cf044723f142dabull
//   CommissionedShort/0/1: rows 0x6b5189408abaa634ull -> 0x314377120173c3b2ull, final_hash 0xf1c6a20e98249e69ull -> 0xdd3b3e8c0e2c6b4full
//   CommissionedShort/0/0: final_hash 0xf1c6a20e98249e69ull -> 0xdd3b3e8c0e2c6b4full
//   CommissionedShort/1/1: rows 0xeadbb02815f9d86full -> 0xfa59d1a1daea5fa1ull, final_hash 0x9b40e34228a87c5full -> 0x21960f8f6bb14475ull
//   CommissionedShort/1/0: final_hash 0x9b40e34228a87c5full -> 0x21960f8f6bb14475ull
//   AccountFx/0/1: rows 0xdb9ade787204062bull -> 0x2fc1bbdf854e7bc2ull, final_hash 0xce5e94959aaa8b72ull -> 0x0f440a3fe5b1668cull
//   AccountFx/0/0: final_hash 0xce5e94959aaa8b72ull -> 0x0f440a3fe5b1668cull
//   Stream/0/1: rows 0x0f37db25fc1f512cull -> 0x5d07d71d7af45568ull, final_hash 0x43bb71c8398ee071ull -> 0x66dd516da3eb328aull
//   Stream/0/0: final_hash 0x43bb71c8398ee071ull -> 0x66dd516da3eb328aull
//   Random01/0/1: rows 0x1032e16efbe21da3ull -> 0xefa88fe4ae7387c2ull, final_hash 0x0037c3ad6c6ada35ull -> 0x4e616563c94d80a9ull
//   Random01/0/0: final_hash 0x0037c3ad6c6ada35ull -> 0x4e616563c94d80a9ull
//   Random01/1/1: rows 0x60c566d13c2c5ff0ull -> 0xba484319dc1a9917ull, final_hash 0xd1c984c0f087baf1ull -> 0x226dac1e01b42a77ull
//   Random01/1/0: final_hash 0xd1c984c0f087baf1ull -> 0x226dac1e01b42a77ull
//   Random02/0/1: rows 0x93a7b0e5fad15223ull -> 0xc71e38b3565b0432ull, final_hash 0xb6889d3c8ebe32fcull -> 0xd7cdc71d531a0847ull
//   Random02/0/0: final_hash 0xb6889d3c8ebe32fcull -> 0xd7cdc71d531a0847ull
//   Random02/1/1: rows 0xd2b8cae940a101ecull -> 0x1175a94a033f9de7ull, final_hash 0x5e03193469b90f2aull -> 0xde0935dcf7e6e909ull
//   Random02/1/0: final_hash 0x5e03193469b90f2aull -> 0xde0935dcf7e6e909ull
//   Random03/0/1: rows 0xddbd8d1d25a5fb6cull -> 0xb0f60628c32f69f7ull, final_hash 0x0b667080962c71bfull -> 0xa72ac6eceb11da99ull
//   Random03/0/0: final_hash 0x0b667080962c71bfull -> 0xa72ac6eceb11da99ull
//   Random03/1/1: rows 0x82fbf19432414cf4ull -> 0x27230b8676426ae3ull, final_hash 0x21d74506233adcabull -> 0xb154de44035844a6ull
//   Random03/1/0: final_hash 0x21d74506233adcabull -> 0xb154de44035844a6ull
//   Random04/0/1: rows 0x72a4810f35193c29ull -> 0xaf237f78a5d328e7ull, final_hash 0x280285e3c34def56ull -> 0x758619585ce0f06aull
//   Random04/0/0: final_hash 0x280285e3c34def56ull -> 0x758619585ce0f06aull
//   Random04/1/1: rows 0x1977e2e069b87ab9ull -> 0x214b4a4921156211ull, final_hash 0x4636126121e1f8efull -> 0x5b7f8ccdd3a6841bull
//   Random04/1/0: final_hash 0x4636126121e1f8efull -> 0x5b7f8ccdd3a6841bull
//   Random05/0/1: rows 0x6a9c6805651a011dull -> 0x91e0916588b1704cull, final_hash 0x4713b82b749584e6ull -> 0x2dfa41d9aa6a5fe6ull
//   Random05/0/0: final_hash 0x4713b82b749584e6ull -> 0x2dfa41d9aa6a5fe6ull
//   Random05/1/1: rows 0x605d165bad7081beull -> 0xe3e3928c248a40c7ull, final_hash 0x2f7dc7ed453a8420ull -> 0x877dd69817370d17ull
//   Random05/1/0: final_hash 0x2f7dc7ed453a8420ull -> 0x877dd69817370d17ull
//   Random06/0/1: rows 0xea19a55a3a006d02ull -> 0xf87e3026be4daf31ull, final_hash 0x92b969cdb8b9b8d8ull -> 0xd6641c5032ea5abbull
//   Random06/0/0: final_hash 0x92b969cdb8b9b8d8ull -> 0xd6641c5032ea5abbull
//   Random06/1/1: rows 0x7832183df1ee7bd0ull -> 0x5bd3fc90dad226dbull, final_hash 0x45edb5132fbf8181ull -> 0xa1e760452fa23398ull
//   Random06/1/0: final_hash 0x45edb5132fbf8181ull -> 0xa1e760452fa23398ull
//   Random07/0/1: rows 0x108f95129c32e65dull -> 0x8260a8ca13421199ull, final_hash 0xdaa4c08a67da464aull -> 0x02491a682b38ef59ull
//   Random07/0/0: final_hash 0xdaa4c08a67da464aull -> 0x02491a682b38ef59ull
//   Random07/1/1: rows 0x027af1cb083615a0ull -> 0xcd97b21cdfd102efull, final_hash 0x2c5a0f63cb9844ebull -> 0xdcdf0a34b0e9a35cull
//   Random07/1/0: final_hash 0x2c5a0f63cb9844ebull -> 0xdcdf0a34b0e9a35cull
//   Random08/0/1: rows 0x660a8a35b265e54bull -> 0x8d681de32aecc8adull, final_hash 0x004b116e168cf180ull -> 0x5e781fd30e0fb6ceull
//   Random08/0/0: final_hash 0x004b116e168cf180ull -> 0x5e781fd30e0fb6ceull
//   Random08/1/1: rows 0xc0c8bf5559d58b05ull -> 0xda375994f45584a9ull, final_hash 0x887059b7a817dcbdull -> 0x9ae5022ef7fa5632ull
//   Random08/1/0: final_hash 0x887059b7a817dcbdull -> 0x9ae5022ef7fa5632ull
//   Random09/0/1: rows 0xdbeac74059d55d58ull -> 0x69c959f9480c8a1eull, final_hash 0x0832c6d37013a9a2ull -> 0xaece0e254934fe1dull
//   Random09/0/0: final_hash 0x0832c6d37013a9a2ull -> 0xaece0e254934fe1dull
//   Random09/1/1: rows 0x5c6e1be56201fc8eull -> 0x7791c4f45e0e11ecull, final_hash 0x32c87bb320f498ecull -> 0x9c5d95905697df4bull
//   Random09/1/0: final_hash 0x32c87bb320f498ecull -> 0x9c5d95905697df4bull
//   Random10/0/1: rows 0x878cb49e15a9d871ull -> 0xdec3b813e785644dull, final_hash 0x43f10bdb43639320ull -> 0x770c69baf1edf99dull
//   Random10/0/0: final_hash 0x43f10bdb43639320ull -> 0x770c69baf1edf99dull
//   Random10/1/1: rows 0x6328cbff7713bdffull -> 0x562e19a136a4ae51ull, final_hash 0x29e800e7a564b34cull -> 0xf199c5b63c7d0ca7ull
//   Random10/1/0: final_hash 0x29e800e7a564b34cull -> 0xf199c5b63c7d0ca7ull
//   Random11/0/1: rows 0xa285c8f2cc732a63ull -> 0xb6855c923d53018cull, final_hash 0x9375b39274d6dcb8ull -> 0x71586d5705ef9191ull
//   Random11/0/0: final_hash 0x9375b39274d6dcb8ull -> 0x71586d5705ef9191ull
//   Random11/1/1: rows 0xfa64c524b454cbfeull -> 0xfc8b17e895298685ull, final_hash 0x3c55606af9df7c75ull -> 0xa78c34f201e438e5ull
//   Random11/1/0: final_hash 0x3c55606af9df7c75ull -> 0xa78c34f201e438e5ull
//   Random12/0/1: rows 0xa3008924769dac7full -> 0x64bc55e2ec0d8826ull, final_hash 0x7277f5462eac34f7ull -> 0xbe602d852ba7e436ull
//   Random12/0/0: final_hash 0x7277f5462eac34f7ull -> 0xbe602d852ba7e436ull
//   Random12/1/1: rows 0x8a9d68e4eb6ed938ull -> 0xa4a6551ff356ecf3ull, final_hash 0xa3d7006f17495b3bull -> 0x7f2a5aec0a9ea850ull
//   Random12/1/0: final_hash 0xa3d7006f17495b3bull -> 0x7f2a5aec0a9ea850ull
//   Random13/0/1: rows 0x71c1e7373063be37ull -> 0xd2b7c2c08f19d53full, final_hash 0xd98c45bead018ef4ull -> 0xf4212ccf834ef291ull
//   Random13/0/0: final_hash 0xd98c45bead018ef4ull -> 0xf4212ccf834ef291ull
//   Random13/1/1: rows 0x510cf293aaa026b0ull -> 0x8d492fd03bf54db0ull, final_hash 0x8b5ab1f0f8b54e63ull -> 0x66846aa435c10ff3ull
//   Random13/1/0: final_hash 0x8b5ab1f0f8b54e63ull -> 0x66846aa435c10ff3ull
//   Random14/0/1: rows 0xf981ee2636414e36ull -> 0xe5206f2023c77213ull, final_hash 0x23576098db512aefull -> 0x0af2277ce8d84ddcull
//   Random14/0/0: final_hash 0x23576098db512aefull -> 0x0af2277ce8d84ddcull
//   Random14/1/1: rows 0x2015326aa270647aull -> 0xb971c2930b3a05a1ull, final_hash 0x17f0015e425778cdull -> 0x59605ce3ec100938ull
//   Random14/1/0: final_hash 0x17f0015e425778cdull -> 0x59605ce3ec100938ull
//   Random15/0/1: rows 0x8ae4f630ecbec912ull -> 0x6fc22af9ae8f78b7ull, final_hash 0x8f8a1768584a1453ull -> 0x06a951b8fcd022a8ull
//   Random15/0/0: final_hash 0x8f8a1768584a1453ull -> 0x06a951b8fcd022a8ull
//   Random15/1/1: rows 0xbad5ea5f1a404b82ull -> 0xd1a6bf3cc2028ef0ull, final_hash 0x1c799ed4eb7895f8ull -> 0x07adfb5d03663f41ull
//   Random15/1/0: final_hash 0x1c799ed4eb7895f8ull -> 0x07adfb5d03663f41ull
//   Random16/0/1: rows 0x5567bcf3e8f88195ull -> 0x40812dd415f2169dull, final_hash 0x4018adaecf3028f5ull -> 0x6c21f4265d40e0faull
//   Random16/0/0: final_hash 0x4018adaecf3028f5ull -> 0x6c21f4265d40e0faull
//   Random16/1/1: rows 0x49d045afff3bf2f7ull -> 0xb78d778984de2a69ull, final_hash 0x70240df611bd4f60ull -> 0x1cf3ddb390cb09a8ull
//   Random16/1/0: final_hash 0x70240df611bd4f60ull -> 0x1cf3ddb390cb09a8ull
//   Random17/0/1: rows 0x9c4df741f7c02f5full -> 0x3d6109a76ec02939ull, final_hash 0xea071600f8078599ull -> 0x13fb7b04c7fb87a0ull
//   Random17/0/0: final_hash 0xea071600f8078599ull -> 0x13fb7b04c7fb87a0ull
//   Random17/1/1: rows 0x5a7b33f913d3227dull -> 0x614389249b75c0c4ull, final_hash 0x63cd6e30d2f52fa8ull -> 0xea85e6281f4dc72cull
//   Random17/1/0: final_hash 0x63cd6e30d2f52fa8ull -> 0xea85e6281f4dc72cull
//   Random18/0/1: rows 0x5a2d65a7c72124aaull -> 0xdfd317b932f92722ull, final_hash 0x0dcd836b3d6fbe33ull -> 0x46c43aea526400e2ull
//   Random18/0/0: final_hash 0x0dcd836b3d6fbe33ull -> 0x46c43aea526400e2ull
//   Random18/1/1: rows 0x4258c66d4b4502cfull -> 0x06733f1f7bbfd8aaull, final_hash 0x5ec74e1343309ba1ull -> 0x78865c7fc2f702d4ull
//   Random18/1/0: final_hash 0x5ec74e1343309ba1ull -> 0x78865c7fc2f702d4ull
//   Random19/0/1: rows 0xf10d22d15428ed8eull -> 0x125b2bc9db4016d6ull, final_hash 0x9cbd3ed2f164ed3eull -> 0x2311f974778a99b4ull
//   Random19/0/0: final_hash 0x9cbd3ed2f164ed3eull -> 0x2311f974778a99b4ull
//   Random19/1/1: rows 0x281cc9ecdd01f8c0ull -> 0x50dd65cb17d68460ull, final_hash 0xa082a78a0d36b86eull -> 0xddbe936d4e0be1d9ull
//   Random19/1/0: final_hash 0xa082a78a0d36b86eull -> 0xddbe936d4e0be1d9ull
//   Random20/0/1: rows 0x1f40df70ead1de45ull -> 0x28457d28e1347e95ull, final_hash 0x0763696b062b26f3ull -> 0x76f014d4090c5e50ull
//   Random20/0/0: final_hash 0x0763696b062b26f3ull -> 0x76f014d4090c5e50ull
//   Random20/1/1: rows 0x23d2beb6a698f6eeull -> 0xda9b3c31cf1aff65ull, final_hash 0xa69f9c6ccbd9d7b8ull -> 0x2546d46ddd4c3ec8ull
//   Random20/1/0: final_hash 0xa69f9c6ccbd9d7b8ull -> 0x2546d46ddd4c3ec8ull
//   Random21/0/1: rows 0x55c3e4e9f1980f7full -> 0xc31e3b3ef5f04061ull, final_hash 0xb4c0bd1efc7e3db0ull -> 0xdf157f1ca57094d5ull
//   Random21/0/0: final_hash 0xb4c0bd1efc7e3db0ull -> 0xdf157f1ca57094d5ull
//   Random21/1/1: rows 0x2c64416f4a102677ull -> 0xc595ba0beb082ff5ull, final_hash 0xab5d3c7b89060398ull -> 0xa9a07c092e5cbe4aull
//   Random21/1/0: final_hash 0xab5d3c7b89060398ull -> 0xa9a07c092e5cbe4aull
//   Random22/0/1: rows 0x0bbfad00b4df3a7full -> 0x39b1a1e214af1b71ull, final_hash 0x2bf9364b0ac4eb32ull -> 0x7eb096ac19c51be8ull
//   Random22/0/0: final_hash 0x2bf9364b0ac4eb32ull -> 0x7eb096ac19c51be8ull
//   Random22/1/1: rows 0xdc11eaaf39e88831ull -> 0xc4431133ab9f5316ull, final_hash 0xe35c4a15410ed42bull -> 0x94000240eb396914ull
//   Random22/1/0: final_hash 0xe35c4a15410ed42bull -> 0x94000240eb396914ull
//   Random23/0/1: rows 0x3bfbe74cca9733e5ull -> 0x88e9b334653c5d1bull, final_hash 0x487df27842af8759ull -> 0x692181ece740f520ull
//   Random23/0/0: final_hash 0x487df27842af8759ull -> 0x692181ece740f520ull
//   Random23/1/1: rows 0x8fee76ab99cfde45ull -> 0xdbc166eaee2702e7ull, final_hash 0xf63f5be919e87909ull -> 0x3be8e1140524bea0ull
//   Random23/1/0: final_hash 0xf63f5be919e87909ull -> 0x3be8e1140524bea0ull
//   Random24/0/1: rows 0xb21e7d012a7035a3ull -> 0x47bc4956ff1981bcull, final_hash 0x98fb8f7efe6f0a89ull -> 0xbc4022cad5d2678dull
//   Random24/0/0: final_hash 0x98fb8f7efe6f0a89ull -> 0xbc4022cad5d2678dull
//   Random24/1/1: rows 0x087459b6228d05b1ull -> 0x11b779b250bb8825ull, final_hash 0x401cc55e480d6705ull -> 0x16d6323c253a047aull
//   Random24/1/0: final_hash 0x401cc55e480d6705ull -> 0x16d6323c253a047aull
//   Random25/0/1: rows 0x05982cf88e3f467bull -> 0x630739fcfe5ae730ull, final_hash 0xe5be9623856c0d92ull -> 0x4e6c74a35bffd099ull
//   Random25/0/0: final_hash 0xe5be9623856c0d92ull -> 0x4e6c74a35bffd099ull
//   Random25/1/1: rows 0x96d96e663efa1237ull -> 0x6fc3d6a61b2b441full, final_hash 0x4422f4d8a37b2b56ull -> 0x24bf05514a48be71ull
//   Random25/1/0: final_hash 0x4422f4d8a37b2b56ull -> 0x24bf05514a48be71ull
//   Random26/0/1: rows 0x4fd2bb5dda406e86ull -> 0x19b737e3e153d627ull, final_hash 0x3eb30132f7a5a542ull -> 0x384bd64ea72fb4ecull
//   Random26/0/0: final_hash 0x3eb30132f7a5a542ull -> 0x384bd64ea72fb4ecull
//   Random26/1/1: rows 0xbd836e3ed26fb6abull -> 0x7ff976c7adad30c9ull, final_hash 0xc1d1437f6298b06eull -> 0x9fbbb22f2258f394ull
//   Random26/1/0: final_hash 0xc1d1437f6298b06eull -> 0x9fbbb22f2258f394ull
//   Random27/0/1: rows 0xf7ebc6bdd0c42c09ull -> 0xc4985ecbd440e079ull, final_hash 0x5dcf9c0f0ad797e0ull -> 0x78cb4a04dd3e3bbeull
//   Random27/0/0: final_hash 0x5dcf9c0f0ad797e0ull -> 0x78cb4a04dd3e3bbeull
//   Random27/1/1: rows 0xaff84e49bcbb7979ull -> 0xaf82312558447c3cull, final_hash 0xdee9a4ab6f07df36ull -> 0x13318af2b10abdc8ull
//   Random27/1/0: final_hash 0xdee9a4ab6f07df36ull -> 0x13318af2b10abdc8ull
//   Random28/0/1: rows 0x3e6d11eed068fc77ull -> 0x837ae299c489902bull, final_hash 0x947b69adb9c7a0ecull -> 0xe7d78d05779c99b9ull
//   Random28/0/0: final_hash 0x947b69adb9c7a0ecull -> 0xe7d78d05779c99b9ull
//   Random28/1/1: rows 0xfeae586bc47eaab3ull -> 0xc7422ca2f5c933a8ull, final_hash 0x6d7d832af0a5ca97ull -> 0xd1d952890fe01f6bull
//   Random28/1/0: final_hash 0x6d7d832af0a5ca97ull -> 0xd1d952890fe01f6bull
//   Random29/0/1: rows 0xc1ee491cccec694dull -> 0xe51c3f3e9eb33821ull, final_hash 0x231ea02044b650e3ull -> 0x4451f6b2205d7e11ull
//   Random29/0/0: final_hash 0x231ea02044b650e3ull -> 0x4451f6b2205d7e11ull
//   Random29/1/1: rows 0x72ed867a6ec57f36ull -> 0xa54b6f75f20f6c3bull, final_hash 0x2129aeae95e343b2ull -> 0xf117fc9f052fe924ull
//   Random29/1/0: final_hash 0x2129aeae95e343b2ull -> 0xf117fc9f052fe924ull
//   Random30/0/1: rows 0xddd5b5d0f3a7fd78ull -> 0x0ef1048e70bdbcaaull, final_hash 0x0b47b5dadeb26ed5ull -> 0x01825618a70d793full
//   Random30/0/0: final_hash 0x0b47b5dadeb26ed5ull -> 0x01825618a70d793full
//   Random30/1/1: rows 0x41ea60dc5e94e9beull -> 0x062767ebde3e6d67ull, final_hash 0x60169a8e9762ce80ull -> 0xe3fdfa3855cffa26ull
//   Random30/1/0: final_hash 0x60169a8e9762ce80ull -> 0xe3fdfa3855cffa26ull
//   Random31/0/1: rows 0x29e6d4090ef0f941ull -> 0x00d5ef982a177c39ull, final_hash 0xa0fc8947571d34caull -> 0x328698fea3a1c566ull
//   Random31/0/0: final_hash 0xa0fc8947571d34caull -> 0x328698fea3a1c566ull
//   Random31/1/1: rows 0x8ad112c1c7ca8231ull -> 0x3d3cf5c3e2bcf77cull, final_hash 0xb71dabeeba16154aull -> 0x7af158bf0533e727ull
//   Random31/1/0: final_hash 0xb71dabeeba16154aull -> 0x7af158bf0533e727ull
//   Random32/0/1: rows 0x5e685245df1a92b1ull -> 0x890bc160f9c55797ull, final_hash 0x235013f8265a98e1ull -> 0x43ddb6e16eeeb6ebull
//   Random32/0/0: final_hash 0x235013f8265a98e1ull -> 0x43ddb6e16eeeb6ebull
//   Random32/1/1: rows 0x164c26dcb267606cull -> 0xdd44e53ccf222547ull, final_hash 0x2fb370bcb0f0cf8dull -> 0x36cc0ba014ceb644ull
//   Random32/1/0: final_hash 0x2fb370bcb0f0cf8dull -> 0x36cc0ba014ceb644ull
//   Random33/0/1: rows 0x6bb54a8880813736ull -> 0xf44ae2f04c90d17bull, final_hash 0xc9b992a14193989dull -> 0xb84381e723b2760bull
//   Random33/0/0: final_hash 0xc9b992a14193989dull -> 0xb84381e723b2760bull
//   Random33/1/1: rows 0xbc7645c8660cae98ull -> 0x1a65c333da616a80ull, final_hash 0x7e42b4f1bd7a1507ull -> 0x98ed1c6560974e5dull
//   Random33/1/0: final_hash 0x7e42b4f1bd7a1507ull -> 0x98ed1c6560974e5dull
//   Random34/0/1: rows 0x260ada9c10443749ull -> 0x38b4c0761be2b9d5ull, final_hash 0x472ecf48ecca1173ull -> 0x13df4d82a8525485ull
//   Random34/0/0: final_hash 0x472ecf48ecca1173ull -> 0x13df4d82a8525485ull
//   Random34/1/1: rows 0xea3704b201eaecc5ull -> 0xff0836eedd61382bull, final_hash 0xd3a95210bad07d43ull -> 0x707b652568db11adull
//   Random34/1/0: final_hash 0xd3a95210bad07d43ull -> 0x707b652568db11adull
//   Random35/0/1: rows 0x5b4d137664c620e8ull -> 0x69d6a6449d989585ull, final_hash 0x511e0a4f20d51972ull -> 0x82f5d1edf3cab1a1ull
//   Random35/0/0: final_hash 0x511e0a4f20d51972ull -> 0x82f5d1edf3cab1a1ull
//   Random35/1/1: rows 0xe8e60ea0d9ee74a2ull -> 0xf7de574e8b68d626ull, final_hash 0x4323ea38535008e3ull -> 0x19afe24ced373259ull
//   Random35/1/0: final_hash 0x4323ea38535008e3ull -> 0x19afe24ced373259ull
//   Random36/0/1: rows 0xfee6d826f1d5a761ull -> 0xc99b7d8795acef57ull, final_hash 0xed180c1a0620dadeull -> 0xd352b754ee31c9daull
//   Random36/0/0: final_hash 0xed180c1a0620dadeull -> 0xd352b754ee31c9daull
//   Random36/1/1: rows 0x7c6cd77c69284902ull -> 0x9d51842db8c4a8efull, final_hash 0x4a04f1adc149777cull -> 0xdbf1ceb9708d5329ull
//   Random36/1/0: final_hash 0x4a04f1adc149777cull -> 0xdbf1ceb9708d5329ull
//   Random37/0/1: rows 0x5d4ac2b156d2f675ull -> 0xa996cdbcd7bab806ull, final_hash 0x682879f13c971e6dull -> 0x864c9319b1581ddeull
//   Random37/0/0: final_hash 0x682879f13c971e6dull -> 0x864c9319b1581ddeull
//   Random37/1/1: rows 0x4f863a72de6b3fe5ull -> 0xaceace7b1ef6a485ull, final_hash 0x192c83b1ace107ebull -> 0x124296cec661b644ull
//   Random37/1/0: final_hash 0x192c83b1ace107ebull -> 0x124296cec661b644ull
//   Random38/0/1: rows 0x85c46ec4136e744cull -> 0x3897c857ec18e67cull, final_hash 0x7eec0a12b20daae8ull -> 0xf97149ee834c0701ull
//   Random38/0/0: final_hash 0x7eec0a12b20daae8ull -> 0xf97149ee834c0701ull
//   Random38/1/1: rows 0x8f5b85237b508b59ull -> 0xd41a32f73f3f4d83ull, final_hash 0x552061144182d8bcull -> 0x6ffae2ca77f650e8ull
//   Random38/1/0: final_hash 0x552061144182d8bcull -> 0x6ffae2ca77f650e8ull
//   Random39/0/1: rows 0x692159fbbc9916ffull -> 0xcbb41e60faa7c837ull, final_hash 0xe18a13dd99a26db3ull -> 0xaf332a035d930716ull
//   Random39/0/0: final_hash 0xe18a13dd99a26db3ull -> 0xaf332a035d930716ull
//   Random39/1/1: rows 0x1df2019f1dbe8837ull -> 0xdc0684cb8ccc6236ull, final_hash 0xcea765ab6814b293ull -> 0x218d121b31d456e8ull
//   Random39/1/0: final_hash 0xcea765ab6814b293ull -> 0x218d121b31d456e8ull
//   Random40/0/1: rows 0x789937c730b9e9bbull -> 0x3d54cb6ef8fb231dull, final_hash 0xfb419d40757a63e2ull -> 0xae6a8c99f328998aull
//   Random40/0/0: final_hash 0xfb419d40757a63e2ull -> 0xae6a8c99f328998aull
//   Random40/1/1: rows 0xdebb12eda8056392ull -> 0x226a5179617d4724ull, final_hash 0x1fa80f6bd4ae77c6ull -> 0x528178f872eac4feull
//   Random40/1/0: final_hash 0x1fa80f6bd4ae77c6ull -> 0x528178f872eac4feull
//   Random41/0/1: rows 0x430d462f2d76b646ull -> 0x5f571ccd29c974a5ull, final_hash 0x6b989956c3f5eeebull -> 0xe8e8bbff74475dacull
//   Random41/0/0: final_hash 0x6b989956c3f5eeebull -> 0xe8e8bbff74475dacull
//   Random41/1/1: rows 0x66f328fad8341649ull -> 0x1ba5dea95b1bfd37ull, final_hash 0x7b12ead27bbfa2ecull -> 0xdcb155b4d707118bull
//   Random41/1/0: final_hash 0x7b12ead27bbfa2ecull -> 0xdcb155b4d707118bull
//   Random42/0/1: rows 0xbe3d6eb2e6a4c7c3ull -> 0x9c6622dda2639df5ull, final_hash 0x5b27e06e813fe7beull -> 0x694b7970a92d8de0ull
//   Random42/0/0: final_hash 0x5b27e06e813fe7beull -> 0x694b7970a92d8de0ull
//   Random42/1/1: rows 0x6584d28317150079ull -> 0x35e13c7e71b937f9ull, final_hash 0x0a068cf6dd8eddc9ull -> 0x04fd77b73748edc9ull
//   Random42/1/0: final_hash 0x0a068cf6dd8eddc9ull -> 0x04fd77b73748edc9ull
//   Random43/0/1: rows 0xcf402b333890b62eull -> 0xf25e2b35f033fa04ull, final_hash 0x536c599cd9c8a739ull -> 0x4b34fc0debfcdc0full
//   Random43/0/0: final_hash 0x536c599cd9c8a739ull -> 0x4b34fc0debfcdc0full
//   Random43/1/1: rows 0xdc63fbc117f5537aull -> 0xef94d02971fd8df7ull, final_hash 0x164c3c6f3502a304ull -> 0x5cc74085ab2e9cfcull
//   Random43/1/0: final_hash 0x164c3c6f3502a304ull -> 0x5cc74085ab2e9cfcull
//   Random44/0/1: rows 0xaf7e39b73b0bfa0dull -> 0xdb391f42efbf1389ull, final_hash 0x729c87f0529404c5ull -> 0xf0f20af42305c1edull
//   Random44/0/0: final_hash 0x729c87f0529404c5ull -> 0xf0f20af42305c1edull
//   Random44/1/1: rows 0xe0bc84e58d798d8cull -> 0x7628621da4f01c15ull, final_hash 0xd3d6450c34dc244dull -> 0x95de750495e4397eull
//   Random44/1/0: final_hash 0xd3d6450c34dc244dull -> 0x95de750495e4397eull
//   Random45/0/1: rows 0x7eff39c31367dc4eull -> 0x545d5101b7112b07ull, final_hash 0xf6aa0812820c9ca0ull -> 0xb19cfff99195e50aull
//   Random45/0/0: final_hash 0xf6aa0812820c9ca0ull -> 0xb19cfff99195e50aull
//   Random45/1/1: rows 0x348867a5feaedd62ull -> 0xe16493ad341fad02ull, final_hash 0x5dd63a78707932aaull -> 0x222bca1653cca5cdull
//   Random45/1/0: final_hash 0x5dd63a78707932aaull -> 0x222bca1653cca5cdull
//   Random46/0/1: rows 0xd03ecbed02fa5745ull -> 0xab1881781ed2dcddull, final_hash 0xd151bbd2debc06aaull -> 0xbf69c8b4a2e01a44ull
//   Random46/0/0: final_hash 0xd151bbd2debc06aaull -> 0xbf69c8b4a2e01a44ull
//   Random46/1/1: rows 0x00ce46d552347059ull -> 0x5a7e1996ab8d2f67ull, final_hash 0x5d2ba403a8ee44d0ull -> 0xfbf0e8931704bcdaull
//   Random46/1/0: final_hash 0x5d2ba403a8ee44d0ull -> 0xfbf0e8931704bcdaull
//   Random47/0/1: rows 0x30785ff127db15f0ull -> 0xe015a111bdafe05full, final_hash 0x918d89593d06130bull -> 0x52d52f80fc7ac8d6ull
//   Random47/0/0: final_hash 0x918d89593d06130bull -> 0x52d52f80fc7ac8d6ull
//   Random47/1/1: rows 0xd0a23bf29bc43b42ull -> 0x2f8f2e1a415c18ccull, final_hash 0xa94d3223369c69b4ull -> 0xbeba43572abe107cull
//   Random47/1/0: final_hash 0xa94d3223369c69b4ull -> 0xbeba43572abe107cull
//   Random48/0/1: rows 0xcc12d1e5e174d31aull -> 0xb7b9ec26cf4794bbull, final_hash 0xe6825902019c5ac6ull -> 0xb4798af50cf3f648ull
//   Random48/0/0: final_hash 0xe6825902019c5ac6ull -> 0xb4798af50cf3f648ull
//   Random48/1/1: rows 0x5fd282fd7b3fc869ull -> 0x57fee585d5ff2aa6ull, final_hash 0x9ad7a9208eecdda1ull -> 0xb95a18c6b589114dull
//   Random48/1/0: final_hash 0x9ad7a9208eecdda1ull -> 0xb95a18c6b589114dull
// expectation corrected (v19-E, 680 values), because v19-E folds live adapter state (pineforge-source-adapter/v4: retired placement rows are erased, the append-only logs fold as running digests; pineforge-pine-scheduler/v3); this host projects one fixed execution hash, so the continuation does not enter; the trades, the trade digest and the three counts did not move; harvested with its switch against main 10f20197 (every old pin reproduced), this tree and V19-E's tip 6e97f272 (identical rows):
//   Quiet/0/1: boundary 0x3a796809e596974dull -> 0xc1c15d580d2b91ddull, rows 0xc8c5fef2737653d1ull -> 0x6f2ef9fb0f46bdb6ull, final_hash 0x7fcbc2aeb4710017ull -> 0xfd89dcb68ffd9f6full
//   Quiet/0/0: boundary 0x3a796809e596974dull -> 0xc1c15d580d2b91ddull, final_hash 0x7fcbc2aeb4710017ull -> 0xfd89dcb68ffd9f6full
//   Quiet/1/1: boundary 0x3e5e8dc513df1e35ull -> 0x25925b8843f8c940ull, rows 0x0eb8899e312a2d42ull -> 0x3f01d574c39a983full, final_hash 0x9f59de4478395359ull -> 0x08472c64f2a3b409ull
//   Quiet/1/0: boundary 0x3e5e8dc513df1e35ull -> 0x25925b8843f8c940ull, final_hash 0x9f59de4478395359ull -> 0x08472c64f2a3b409ull
//   HoldLongFull/0/1: boundary 0x77c1e3a5e1143ba2ull -> 0xf7ee6fe81728a11eull, rows 0x89fbfe880001bea0ull -> 0x245fab3eff4d7559ull, final_hash 0x314185ce5f198ed2ull -> 0x68a09e458dc41ed9ull
//   HoldLongFull/0/0: boundary 0x77c1e3a5e1143ba2ull -> 0xf7ee6fe81728a11eull, final_hash 0x314185ce5f198ed2ull -> 0x68a09e458dc41ed9ull
//   HoldLongFull/1/1: boundary 0xbe0c95bd4cd89cadull -> 0x74ba83122973ae7bull, rows 0x66f6cddf7a5a74e4ull -> 0xa773cd9e004bc143ull, final_hash 0x2dc5bb26f3b04821ull -> 0xf7d8d3d0b26bcfb1ull
//   HoldLongFull/1/0: boundary 0xbe0c95bd4cd89cadull -> 0x74ba83122973ae7bull, final_hash 0x2dc5bb26f3b04821ull -> 0xf7d8d3d0b26bcfb1ull
//   MarginCalls/0/1: boundary 0xf9e74f3a91b15d94ull -> 0xf01f77fadacf9b1bull, rows 0xb1909807bff1764eull -> 0x720c4e8e6c1151d7ull, final_hash 0x2b840c18dd39f1c6ull -> 0x1423cb11eff138efull
//   MarginCalls/0/0: boundary 0xf9e74f3a91b15d94ull -> 0xf01f77fadacf9b1bull, final_hash 0x2b840c18dd39f1c6ull -> 0x1423cb11eff138efull
//   MarginCalls/1/1: boundary 0xaf3e6f518f7a0e2full -> 0x04552ef5dd6b0248ull, rows 0x513f1874b2ab78d7ull -> 0x34a90870ea8ff4dfull, final_hash 0x6c821aa201775ed6ull -> 0x39b0b7d450ea1d23ull
//   MarginCalls/1/0: boundary 0xaf3e6f518f7a0e2full -> 0x04552ef5dd6b0248ull, final_hash 0x6c821aa201775ed6ull -> 0x39b0b7d450ea1d23ull
//   MarginCallCycles/0/1: boundary 0x0b3084cf77ce43f2ull -> 0xe517ae23a9d9cd84ull, rows 0x7bba702b498455c7ull -> 0x09d31e44e56049a0ull, final_hash 0xcd53400b82e5c5efull -> 0xd6e5d9e3761d70f7ull
//   MarginCallCycles/0/0: boundary 0x0b3084cf77ce43f2ull -> 0xe517ae23a9d9cd84ull, final_hash 0xcd53400b82e5c5efull -> 0xd6e5d9e3761d70f7ull
//   MarginCallCycles/1/1: boundary 0x0eb82b1316349883ull -> 0x74fb06c3e47e091eull, rows 0xc177930f1e113f4dull -> 0x3015bbe850ee059dull, final_hash 0x0f82109b17bf1707ull -> 0x1a3d548af01065b8ull
//   MarginCallCycles/1/0: boundary 0x0eb82b1316349883ull -> 0x74fb06c3e47e091eull, final_hash 0x0f82109b17bf1707ull -> 0x1a3d548af01065b8ull
//   Bracket/0/1: boundary 0x06432083fa66b951ull -> 0xad121243d42812f0ull, rows 0x9c39620356824df1ull -> 0xc34f99dbe945355dull, final_hash 0x1bc18c13b13001d5ull -> 0xe393d0e31b6c86dbull
//   Bracket/0/0: boundary 0x06432083fa66b951ull -> 0xad121243d42812f0ull, final_hash 0x1bc18c13b13001d5ull -> 0xe393d0e31b6c86dbull
//   Bracket/1/1: boundary 0xc19a44d3151ae7cdull -> 0x42b52abab2bf3209ull, rows 0x90e62865c5f88613ull -> 0xee291f58ffb7864dull, final_hash 0xdf15239ff6e52b85ull -> 0xa953041c662027b9ull
//   Bracket/1/0: boundary 0xc19a44d3151ae7cdull -> 0x42b52abab2bf3209ull, final_hash 0xdf15239ff6e52b85ull -> 0xa953041c662027b9ull
//   Trail/0/1: boundary 0x6bed421c961133c2ull -> 0x38951256c0c8ae91ull, rows 0x3890234a486c20fbull -> 0x630e44444886533full, final_hash 0x1fb783b27fc69cfbull -> 0x0a3d59197f3fbeeeull
//   Trail/0/0: boundary 0x6bed421c961133c2ull -> 0x38951256c0c8ae91ull, final_hash 0x1fb783b27fc69cfbull -> 0x0a3d59197f3fbeeeull
//   Trail/1/1: boundary 0xeb781aa91194bd1cull -> 0x85f94fedc6115fe3ull, rows 0xc8b7a3b36dbb4168ull -> 0x100ea0b5c2385430ull, final_hash 0xca5f22b6b913959full -> 0x913d53654651ef64ull
//   Trail/1/0: boundary 0xeb781aa91194bd1cull -> 0x85f94fedc6115fe3ull, final_hash 0xca5f22b6b913959full -> 0x913d53654651ef64ull
//   DualStops/0/1: boundary 0xf6aaeda950ca9e9full -> 0xbe6893046a46cb96ull, rows 0x9bf10a8ebe9e9b42ull -> 0x95b5ee2aec79ec7cull, final_hash 0x73d3bc6580643304ull -> 0x3ebb8ec1e50f9ed1ull
//   DualStops/0/0: boundary 0xf6aaeda950ca9e9full -> 0xbe6893046a46cb96ull, final_hash 0x73d3bc6580643304ull -> 0x3ebb8ec1e50f9ed1ull
//   DualStops/1/1: boundary 0xdb47cf4ac5f5a7e3ull -> 0xebbf122a6c461306ull, rows 0x67aeaafbaca21d10ull -> 0xb4bc6d57975026c4ull, final_hash 0xa7092be33e24f8f9ull -> 0x7ee6f826d7537cc1ull
//   DualStops/1/0: boundary 0xdb47cf4ac5f5a7e3ull -> 0xebbf122a6c461306ull, final_hash 0xa7092be33e24f8f9ull -> 0x7ee6f826d7537cc1ull
//   InvertedStops/0/1: boundary 0x63d7083bd60d7b76ull -> 0x049f870d696c86d6ull, rows 0x3c74297c14f57223ull -> 0x6c97ddc3cc3bc830ull, final_hash 0x861579348f792fb6ull -> 0x92d980a9427423eeull
//   InvertedStops/0/0: boundary 0x63d7083bd60d7b76ull -> 0x049f870d696c86d6ull, final_hash 0x861579348f792fb6ull -> 0x92d980a9427423eeull
//   InvertedStops/1/1: boundary 0x122cf60fedfe6893ull -> 0x77643e8c893982c3ull, rows 0xd1e2c12219d76eb9ull -> 0xfaede1fa4ce13f90ull, final_hash 0xc98f7ac165556e38ull -> 0x18c13857d9dfa263ull
//   InvertedStops/1/0: boundary 0x122cf60fedfe6893ull -> 0x77643e8c893982c3ull, final_hash 0xc98f7ac165556e38ull -> 0x18c13857d9dfa263ull
//   PendingParent/0/1: boundary 0x2f5add8e063b291eull -> 0x6721cf5983214d9eull, rows 0x6830a53c32326397ull -> 0xc139da1140ad7563ull, final_hash 0xd90bc7468c38a9ebull -> 0xab2eaed98b0f009aull
//   PendingParent/0/0: boundary 0x2f5add8e063b291eull -> 0x6721cf5983214d9eull, final_hash 0xd90bc7468c38a9ebull -> 0xab2eaed98b0f009aull
//   PendingParent/1/1: boundary 0x3b740612b8fc9b1cull -> 0x298f49712d4af19aull, rows 0x8178bdae0e1a3f9eull -> 0xa624ebd2d2ec64a5ull, final_hash 0x885afddb8d023efeull -> 0x660fa440f23c5696ull
//   PendingParent/1/0: boundary 0x3b740612b8fc9b1cull -> 0x298f49712d4af19aull, final_hash 0x885afddb8d023efeull -> 0x660fa440f23c5696ull
//   GappedAdd/0/1: boundary 0xfccd2a52f56e4919ull -> 0x801838fc90033739ull, rows 0xe5c0cb20f459db08ull -> 0x8259b732e34ac913ull, final_hash 0x9ebb2f3cb5791396ull -> 0x58b9e653d25a4647ull
//   GappedAdd/0/0: boundary 0xfccd2a52f56e4919ull -> 0x801838fc90033739ull, final_hash 0x9ebb2f3cb5791396ull -> 0x58b9e653d25a4647ull
//   GappedAdd/1/1: boundary 0x104cb81d0f561ec3ull -> 0x8429bf8f9c179793ull, rows 0xf6ee5af1d423e76dull -> 0xa8491ce8abf7d3ffull, final_hash 0xf41267d4b469b3e6ull -> 0x803cb88784ce9026ull
//   GappedAdd/1/0: boundary 0x104cb81d0f561ec3ull -> 0x8429bf8f9c179793ull, final_hash 0xf41267d4b469b3e6ull -> 0x803cb88784ce9026ull
//   DeclinedReversal/0/1: boundary 0x3cd2b3ecbe08576full -> 0x4261900d11067be0ull, rows 0xbcc27c75c81f9cfcull -> 0x0e153d0a5a977c02ull, final_hash 0x0bb474c848b2df55ull -> 0xc97b9757bb1149e5ull
//   DeclinedReversal/0/0: boundary 0x3cd2b3ecbe08576full -> 0x4261900d11067be0ull, final_hash 0x0bb474c848b2df55ull -> 0xc97b9757bb1149e5ull
//   DeclinedReversal/1/1: boundary 0x1bbc907ccf07cbb4ull -> 0xae41af895aa1b10full, rows 0xacfeb029ac5b58a2ull -> 0x79084294eee2429aull, final_hash 0x1bd3ca07887fcbe8ull -> 0xb0669ffe8f0e2a01ull
//   DeclinedReversal/1/0: boundary 0x1bbc907ccf07cbb4ull -> 0xae41af895aa1b10full, final_hash 0x1bd3ca07887fcbe8ull -> 0xb0669ffe8f0e2a01ull
//   CalcOnFills/0/1: boundary 0xba4f5c603172fe8eull -> 0xfcdb5c78d844c1fdull, rows 0x1ee0e8388da66ecdull -> 0x8fce931c6789b396ull, final_hash 0xe2dca494134c93f1ull -> 0xfe5dc3ec475477d9ull
//   CalcOnFills/0/0: boundary 0xba4f5c603172fe8eull -> 0xfcdb5c78d844c1fdull, final_hash 0xe2dca494134c93f1ull -> 0xfe5dc3ec475477d9ull
//   CalcOnFills/1/1: boundary 0x640a77240fe579baull -> 0x8ae0abb767b7b0bbull, rows 0xbc525727c762e4f8ull -> 0x0b03280df257cee7ull, final_hash 0x7089025bc0e91262ull -> 0xcd17129763baf911ull
//   CalcOnFills/1/0: boundary 0x640a77240fe579baull -> 0x8ae0abb767b7b0bbull, final_hash 0x7089025bc0e91262ull -> 0xcd17129763baf911ull
//   CloseOrders/0/1: boundary 0xf7b97b5d5fe9e8a2ull -> 0x11242155751e54f3ull, rows 0xeec40b1fff0b8920ull -> 0x49267a5dd6a221c1ull, final_hash 0x51f605644deea034ull -> 0x2d39ec28cc86f100ull
//   CloseOrders/0/0: boundary 0xf7b97b5d5fe9e8a2ull -> 0x11242155751e54f3ull, final_hash 0x51f605644deea034ull -> 0x2d39ec28cc86f100ull
//   CloseOrders/1/1: boundary 0x6c3cb6fd4bdd2259ull -> 0xb4ba8101e18b4baeull, rows 0x9a52f0861ef94044ull -> 0x25941e4f7062f84bull, final_hash 0x10c3b0649de953bdull -> 0x6281f01aff005efeull
//   CloseOrders/1/0: boundary 0x6c3cb6fd4bdd2259ull -> 0xb4ba8101e18b4baeull, final_hash 0x10c3b0649de953bdull -> 0x6281f01aff005efeull
//   CloseOrdersSlipped/0/1: boundary 0xc31775f51ab71d4aull -> 0xf41f34b44f14ed1bull, rows 0xa2a9e3378f4b155aull -> 0x88cca9165f3f9ca5ull, final_hash 0x2bd4d450a501719bull -> 0x184081a51dee14b6ull
//   CloseOrdersSlipped/0/0: boundary 0xc31775f51ab71d4aull -> 0xf41f34b44f14ed1bull, final_hash 0x2bd4d450a501719bull -> 0x184081a51dee14b6ull
//   CloseOrdersSlipped/1/1: boundary 0xd5bda1340aa7860cull -> 0xefc7d84261df23b7ull, rows 0x21b19021bfd0becdull -> 0x0952c5f9a055c769ull, final_hash 0x4f7dc4d8f1ff659aull -> 0xdbb9a359df5b7ba7ull
//   CloseOrdersSlipped/1/0: boundary 0xd5bda1340aa7860cull -> 0xefc7d84261df23b7ull, final_hash 0x4f7dc4d8f1ff659aull -> 0xdbb9a359df5b7ba7ull
//   IntradayLoss/0/1: boundary 0xa2d0100260e3325cull -> 0x45d88fb7f59423e4ull, rows 0x1b8d617a36ed7938ull -> 0xf597c17beff44c38ull, final_hash 0x29b318c0c276f639ull -> 0xb18331055f670401ull
//   IntradayLoss/0/0: boundary 0xa2d0100260e3325cull -> 0x45d88fb7f59423e4ull, final_hash 0x29b318c0c276f639ull -> 0xb18331055f670401ull
//   IntradayLoss/1/1: boundary 0x4218985c7d966e5aull -> 0xdccf9450e8e7c00cull, rows 0x3feb98e03c9470ccull -> 0x488f8a32366e0cafull, final_hash 0x4c28e687b7134e5aull -> 0x08be7263bb9faf0eull
//   IntradayLoss/1/0: boundary 0x4218985c7d966e5aull -> 0xdccf9450e8e7c00cull, final_hash 0x4c28e687b7134e5aull -> 0x08be7263bb9faf0eull
//   IntradayCapDeferred/0/1: boundary 0x15da745af830ffcdull -> 0x477d0d155ce99044ull, rows 0x2866b495085da45bull -> 0xd36b92908117e322ull, final_hash 0xbc0f1bf5934650b3ull -> 0xd7b1c15ee8d83724ull
//   IntradayCapDeferred/0/0: boundary 0x15da745af830ffcdull -> 0x477d0d155ce99044ull, final_hash 0xbc0f1bf5934650b3ull -> 0xd7b1c15ee8d83724ull
//   IntradayCapDeferred/1/1: boundary 0x3cc7435072549abbull -> 0x1b27e4ab14777901ull, rows 0xcfeaab75eb875edbull -> 0xbc24b0cb7453804bull, final_hash 0xe597a163bba24ba0ull -> 0x58271303a14cab9bull
//   IntradayCapDeferred/1/0: boundary 0x3cc7435072549abbull -> 0x1b27e4ab14777901ull, final_hash 0xe597a163bba24ba0ull -> 0x58271303a14cab9bull
//   PreopenSlice/0/1: boundary 0xa25d1b40867ae09full -> 0x85bac68b85fa1b10ull, rows 0x8c551e84339a2da2ull -> 0xba4b398db082d988ull, final_hash 0x66bf7f75f3719669ull -> 0xc4645f9196ec1c52ull
//   PreopenSlice/0/0: boundary 0xa25d1b40867ae09full -> 0x85bac68b85fa1b10ull, final_hash 0x66bf7f75f3719669ull -> 0xc4645f9196ec1c52ull
//   PreopenSlice/1/1: boundary 0xa7f38895d5c93ad1ull -> 0x3c681ec4f8ea88e9ull, rows 0xe5284fbfbf5fd9baull -> 0xcfdbbdabfcceb515ull, final_hash 0xc6aff12be76ec96cull -> 0x43fed91080dfbea0ull
//   PreopenSlice/1/0: boundary 0xa7f38895d5c93ad1ull -> 0x3c681ec4f8ea88e9ull, final_hash 0xc6aff12be76ec96cull -> 0x43fed91080dfbea0ull
//   SameBarBatch/0/1: boundary 0xc0a908d47cd6851dull -> 0xd8c6014359e3436dull, rows 0xe0e239162893b61eull -> 0x56ce4bb7913dd63dull, final_hash 0x6e0321e00827705bull -> 0x1e3f3c2b9879352full
//   SameBarBatch/0/0: boundary 0xc0a908d47cd6851dull -> 0xd8c6014359e3436dull, final_hash 0x6e0321e00827705bull -> 0x1e3f3c2b9879352full
//   SameBarBatch/1/1: boundary 0xecdaef1c87a79565ull -> 0xb74c80da185d6f7cull, rows 0xbc52a698e423cf9full -> 0xd3659fc4f7228afcull, final_hash 0x0cf044723f142dabull -> 0xcc0463b3d75fe13cull
//   SameBarBatch/1/0: boundary 0xecdaef1c87a79565ull -> 0xb74c80da185d6f7cull, final_hash 0x0cf044723f142dabull -> 0xcc0463b3d75fe13cull
//   CommissionedShort/0/1: boundary 0x4c7e8fa831c332aeull -> 0xb3b9a9d400a706b7ull, rows 0x314377120173c3b2ull -> 0xe36126265b8bf576ull, final_hash 0xdd3b3e8c0e2c6b4full -> 0x23caa9e57f9f6fb8ull
//   CommissionedShort/0/0: boundary 0x4c7e8fa831c332aeull -> 0xb3b9a9d400a706b7ull, final_hash 0xdd3b3e8c0e2c6b4full -> 0x23caa9e57f9f6fb8ull
//   CommissionedShort/1/1: boundary 0xd54616be8ae3b83bull -> 0x1fba48a99176b809ull, rows 0xfa59d1a1daea5fa1ull -> 0x8599d32cc4e3f365ull, final_hash 0x21960f8f6bb14475ull -> 0xc1bb33f8955d526dull
//   CommissionedShort/1/0: boundary 0xd54616be8ae3b83bull -> 0x1fba48a99176b809ull, final_hash 0x21960f8f6bb14475ull -> 0xc1bb33f8955d526dull
//   AccountFx/0/1: boundary 0xb0c3cf3dca4c267cull -> 0x7ea7cc0696e4e706ull, rows 0x2fc1bbdf854e7bc2ull -> 0x5d06a315cd828e3aull, final_hash 0x0f440a3fe5b1668cull -> 0xf3a8b7577af41cbcull
//   AccountFx/0/0: boundary 0xb0c3cf3dca4c267cull -> 0x7ea7cc0696e4e706ull, final_hash 0x0f440a3fe5b1668cull -> 0xf3a8b7577af41cbcull
//   Stream/0/1: boundary 0xe42d13e76b592aaeull -> 0xc15d422469fc217full, rows 0x5d07d71d7af45568ull -> 0x424b81514797c8b8ull, final_hash 0x66dd516da3eb328aull -> 0xc9c5e2681a211fdaull
//   Stream/0/0: boundary 0xe42d13e76b592aaeull -> 0xc15d422469fc217full, final_hash 0x66dd516da3eb328aull -> 0xc9c5e2681a211fdaull
//   Random01/0/1: boundary 0x4d2031191e1093b0ull -> 0x7b26a7a4fd8ca837ull, rows 0xefa88fe4ae7387c2ull -> 0x8b38d2c0ee3ae09bull, final_hash 0x4e616563c94d80a9ull -> 0x266b3c97e2229932ull
//   Random01/0/0: boundary 0x4d2031191e1093b0ull -> 0x7b26a7a4fd8ca837ull, final_hash 0x4e616563c94d80a9ull -> 0x266b3c97e2229932ull
//   Random01/1/1: boundary 0x81cecf50938a562eull -> 0x240a7d06f5858192ull, rows 0xba484319dc1a9917ull -> 0x5a4bde6c69234036ull, final_hash 0x226dac1e01b42a77ull -> 0xc2da049b01eede0eull
//   Random01/1/0: boundary 0x81cecf50938a562eull -> 0x240a7d06f5858192ull, final_hash 0x226dac1e01b42a77ull -> 0xc2da049b01eede0eull
//   Random02/0/1: boundary 0x21c13d9ee67d7756ull -> 0xf50e670c28558c70ull, rows 0xc71e38b3565b0432ull -> 0xc237af8c6ea5d8a0ull, final_hash 0xd7cdc71d531a0847ull -> 0x785608d44d074ae6ull
//   Random02/0/0: boundary 0x21c13d9ee67d7756ull -> 0xf50e670c28558c70ull, final_hash 0xd7cdc71d531a0847ull -> 0x785608d44d074ae6ull
//   Random02/1/1: boundary 0x547842ec040b5cf3ull -> 0x32b5473f018894caull, rows 0x1175a94a033f9de7ull -> 0xbbb6be89045a263dull, final_hash 0xde0935dcf7e6e909ull -> 0x537ce6356efa7dcdull
//   Random02/1/0: boundary 0x547842ec040b5cf3ull -> 0x32b5473f018894caull, final_hash 0xde0935dcf7e6e909ull -> 0x537ce6356efa7dcdull
//   Random03/0/1: boundary 0xa646a7a6775183bbull -> 0x1058a57a23480c81ull, rows 0xb0f60628c32f69f7ull -> 0xc3e663e104e7a7ccull, final_hash 0xa72ac6eceb11da99ull -> 0x84c305db789fc12bull
//   Random03/0/0: boundary 0xa646a7a6775183bbull -> 0x1058a57a23480c81ull, final_hash 0xa72ac6eceb11da99ull -> 0x84c305db789fc12bull
//   Random03/1/1: boundary 0xdacf1b653735b785ull -> 0x7342e439906b6b8eull, rows 0x27230b8676426ae3ull -> 0x94231d2d60e49098ull, final_hash 0xb154de44035844a6ull -> 0xfe7cab3757c85231ull
//   Random03/1/0: boundary 0xdacf1b653735b785ull -> 0x7342e439906b6b8eull, final_hash 0xb154de44035844a6ull -> 0xfe7cab3757c85231ull
//   Random04/0/1: boundary 0x827062174c292e33ull -> 0xc803c2750b61157dull, rows 0xaf237f78a5d328e7ull -> 0x32e6028cb8a54dc8ull, final_hash 0x758619585ce0f06aull -> 0x84461297f142b9efull
//   Random04/0/0: boundary 0x827062174c292e33ull -> 0xc803c2750b61157dull, final_hash 0x758619585ce0f06aull -> 0x84461297f142b9efull
//   Random04/1/1: boundary 0x8e1f66ee2672c150ull -> 0xaf56d9261eb50536ull, rows 0x214b4a4921156211ull -> 0xfece30308981fb23ull, final_hash 0x5b7f8ccdd3a6841bull -> 0xcd21899a90f1d564ull
//   Random04/1/0: boundary 0x8e1f66ee2672c150ull -> 0xaf56d9261eb50536ull, final_hash 0x5b7f8ccdd3a6841bull -> 0xcd21899a90f1d564ull
//   Random05/0/1: boundary 0x4f6a298d6110d99eull -> 0xc8efa2a84661d593ull, rows 0x91e0916588b1704cull -> 0x90b1a6e9fbe4e13full, final_hash 0x2dfa41d9aa6a5fe6ull -> 0x2dd0cf2ce3ea761eull
//   Random05/0/0: boundary 0x4f6a298d6110d99eull -> 0xc8efa2a84661d593ull, final_hash 0x2dfa41d9aa6a5fe6ull -> 0x2dd0cf2ce3ea761eull
//   Random05/1/1: boundary 0x21419c17e261a575ull -> 0x18519fd8ab2ecf78ull, rows 0xe3e3928c248a40c7ull -> 0x967a69d448f6b43aull, final_hash 0x877dd69817370d17ull -> 0x1733e9f06b55202cull
//   Random05/1/0: boundary 0x21419c17e261a575ull -> 0x18519fd8ab2ecf78ull, final_hash 0x877dd69817370d17ull -> 0x1733e9f06b55202cull
//   Random06/0/1: boundary 0x207d998dcee18ab4ull -> 0x2a682a4ea3dcae53ull, rows 0xf87e3026be4daf31ull -> 0x1859b011dfeed652ull, final_hash 0xd6641c5032ea5abbull -> 0xbe2d610924b8c00dull
//   Random06/0/0: boundary 0x207d998dcee18ab4ull -> 0x2a682a4ea3dcae53ull, final_hash 0xd6641c5032ea5abbull -> 0xbe2d610924b8c00dull
//   Random06/1/1: boundary 0x1086fde5c53f188aull -> 0xcfa38c06a6347474ull, rows 0x5bd3fc90dad226dbull -> 0x14e300d8b24c6c40ull, final_hash 0xa1e760452fa23398ull -> 0x814550b3d8ab202aull
//   Random06/1/0: boundary 0x1086fde5c53f188aull -> 0xcfa38c06a6347474ull, final_hash 0xa1e760452fa23398ull -> 0x814550b3d8ab202aull
//   Random07/0/1: boundary 0x165d4fa1be350b54ull -> 0xa97e5a85a99d870full, rows 0x8260a8ca13421199ull -> 0x232efbe10e5b744dull, final_hash 0x02491a682b38ef59ull -> 0xc1850e436ab19a88ull
//   Random07/0/0: boundary 0x165d4fa1be350b54ull -> 0xa97e5a85a99d870full, final_hash 0x02491a682b38ef59ull -> 0xc1850e436ab19a88ull
//   Random07/1/1: boundary 0x3e85a873a858b8cdull -> 0xc6df3016ec6c9491ull, rows 0xcd97b21cdfd102efull -> 0x2f8088fa08ed52bdull, final_hash 0xdcdf0a34b0e9a35cull -> 0x24806c18caab7670ull
//   Random07/1/0: boundary 0x3e85a873a858b8cdull -> 0xc6df3016ec6c9491ull, final_hash 0xdcdf0a34b0e9a35cull -> 0x24806c18caab7670ull
//   Random08/0/1: boundary 0xa666797d7249ecd2ull -> 0xdf32ef61cd4e19eeull, rows 0x8d681de32aecc8adull -> 0xfd32cff83453f293ull, final_hash 0x5e781fd30e0fb6ceull -> 0x23acd097ec38f43aull
//   Random08/0/0: boundary 0xa666797d7249ecd2ull -> 0xdf32ef61cd4e19eeull, final_hash 0x5e781fd30e0fb6ceull -> 0x23acd097ec38f43aull
//   Random08/1/1: boundary 0x1fb681d8cfb64e4full -> 0x869ee3e727ef0b05ull, rows 0xda375994f45584a9ull -> 0x64f491f787b05affull, final_hash 0x9ae5022ef7fa5632ull -> 0x11144c9c51cb89f3ull
//   Random08/1/0: boundary 0x1fb681d8cfb64e4full -> 0x869ee3e727ef0b05ull, final_hash 0x9ae5022ef7fa5632ull -> 0x11144c9c51cb89f3ull
//   Random09/0/1: boundary 0x3ab5563f57f935ecull -> 0xf123ed994915e172ull, rows 0x69c959f9480c8a1eull -> 0xe262ad1d42b22aa2ull, final_hash 0xaece0e254934fe1dull -> 0x24d07dfd4c311e09ull
//   Random09/0/0: boundary 0x3ab5563f57f935ecull -> 0xf123ed994915e172ull, final_hash 0xaece0e254934fe1dull -> 0x24d07dfd4c311e09ull
//   Random09/1/1: boundary 0xf67d60931403ce44ull -> 0x28f03f19f3977a71ull, rows 0x7791c4f45e0e11ecull -> 0x29fa1939a71c5214ull, final_hash 0x9c5d95905697df4bull -> 0xf22f979ee11a143full
//   Random09/1/0: boundary 0xf67d60931403ce44ull -> 0x28f03f19f3977a71ull, final_hash 0x9c5d95905697df4bull -> 0xf22f979ee11a143full
//   Random10/0/1: boundary 0xf05ce13437fabeaeull -> 0xb3861d80e682c693ull, rows 0xdec3b813e785644dull -> 0xe5b5b2919d650a05ull, final_hash 0x770c69baf1edf99dull -> 0x92408fc414e06780ull
//   Random10/0/0: boundary 0xf05ce13437fabeaeull -> 0xb3861d80e682c693ull, final_hash 0x770c69baf1edf99dull -> 0x92408fc414e06780ull
//   Random10/1/1: boundary 0x20095f145e036998ull -> 0x69fe10c28684def0ull, rows 0x562e19a136a4ae51ull -> 0x10dfb593a8ec827cull, final_hash 0xf199c5b63c7d0ca7ull -> 0x6a8371ba10724f52ull
//   Random10/1/0: boundary 0x20095f145e036998ull -> 0x69fe10c28684def0ull, final_hash 0xf199c5b63c7d0ca7ull -> 0x6a8371ba10724f52ull
//   Random11/0/1: boundary 0xf1ee73f462e322ffull -> 0x90100a03a86d0cdbull, rows 0xb6855c923d53018cull -> 0x016b0db6bef2264cull, final_hash 0x71586d5705ef9191ull -> 0x185f0857180c5a28ull
//   Random11/0/0: boundary 0xf1ee73f462e322ffull -> 0x90100a03a86d0cdbull, final_hash 0x71586d5705ef9191ull -> 0x185f0857180c5a28ull
//   Random11/1/1: boundary 0x4480ce0e9b981361ull -> 0x84170dd33baa79d9ull, rows 0xfc8b17e895298685ull -> 0x1a59bcbe0a910135ull, final_hash 0xa78c34f201e438e5ull -> 0x41861834717a9917ull
//   Random11/1/0: boundary 0x4480ce0e9b981361ull -> 0x84170dd33baa79d9ull, final_hash 0xa78c34f201e438e5ull -> 0x41861834717a9917ull
//   Random12/0/1: boundary 0xcb7a9a8ed7fb6443ull -> 0xc3249ab4cf05233bull, rows 0x64bc55e2ec0d8826ull -> 0xf9f7de7a15130b6cull, final_hash 0xbe602d852ba7e436ull -> 0x39560e1c6a315bbdull
//   Random12/0/0: boundary 0xcb7a9a8ed7fb6443ull -> 0xc3249ab4cf05233bull, final_hash 0xbe602d852ba7e436ull -> 0x39560e1c6a315bbdull
//   Random12/1/1: boundary 0x0ea84080b0b164c1ull -> 0x4ac8b5d9d42b86f5ull, rows 0xa4a6551ff356ecf3ull -> 0xb525118494281087ull, final_hash 0x7f2a5aec0a9ea850ull -> 0x322ae8f4196b3e75ull
//   Random12/1/0: boundary 0x0ea84080b0b164c1ull -> 0x4ac8b5d9d42b86f5ull, final_hash 0x7f2a5aec0a9ea850ull -> 0x322ae8f4196b3e75ull
//   Random13/0/1: boundary 0x80722153bbe06a5full -> 0xc330ac11cbbddd41ull, rows 0xd2b7c2c08f19d53full -> 0xe0a3d24e78674f95ull, final_hash 0xf4212ccf834ef291ull -> 0xefab5484e3574594ull
//   Random13/0/0: boundary 0x80722153bbe06a5full -> 0xc330ac11cbbddd41ull, final_hash 0xf4212ccf834ef291ull -> 0xefab5484e3574594ull
//   Random13/1/1: boundary 0xcd91de6cb5d23ce8ull -> 0xcdb3c6546824667dull, rows 0x8d492fd03bf54db0ull -> 0x653d5c4469730325ull, final_hash 0x66846aa435c10ff3ull -> 0x027984836057c1fbull
//   Random13/1/0: boundary 0xcd91de6cb5d23ce8ull -> 0xcdb3c6546824667dull, final_hash 0x66846aa435c10ff3ull -> 0x027984836057c1fbull
//   Random14/0/1: boundary 0x02f8f843d94bb9d0ull -> 0x3bc54d3dda74eed1ull, rows 0xe5206f2023c77213ull -> 0x39e24e8c4c0cf5e8ull, final_hash 0x0af2277ce8d84ddcull -> 0x4da290343bef0430ull
//   Random14/0/0: boundary 0x02f8f843d94bb9d0ull -> 0x3bc54d3dda74eed1ull, final_hash 0x0af2277ce8d84ddcull -> 0x4da290343bef0430ull
//   Random14/1/1: boundary 0x9655806fda540677ull -> 0x082506120a682f91ull, rows 0xb971c2930b3a05a1ull -> 0xa87115943d8a4576ull, final_hash 0x59605ce3ec100938ull -> 0xaf54857aebe2069eull
//   Random14/1/0: boundary 0x9655806fda540677ull -> 0x082506120a682f91ull, final_hash 0x59605ce3ec100938ull -> 0xaf54857aebe2069eull
//   Random15/0/1: boundary 0x9f843a2c67213404ull -> 0x8d19883bfd7b9827ull, rows 0x6fc22af9ae8f78b7ull -> 0x617a8b521ffd19a8ull, final_hash 0x06a951b8fcd022a8ull -> 0xc5c912afdfb5429eull
//   Random15/0/0: boundary 0x9f843a2c67213404ull -> 0x8d19883bfd7b9827ull, final_hash 0x06a951b8fcd022a8ull -> 0xc5c912afdfb5429eull
//   Random15/1/1: boundary 0xf4d6b20326bdd170ull -> 0xce37c225571916fbull, rows 0xd1a6bf3cc2028ef0ull -> 0x5ea9fcc2c1385c3full, final_hash 0x07adfb5d03663f41ull -> 0xf1a244775b55839dull
//   Random15/1/0: boundary 0xf4d6b20326bdd170ull -> 0xce37c225571916fbull, final_hash 0x07adfb5d03663f41ull -> 0xf1a244775b55839dull
//   Random16/0/1: boundary 0x41fc01b452c91af6ull -> 0xc6936cda82ca4015ull, rows 0x40812dd415f2169dull -> 0x92ab4831c042bfa2ull, final_hash 0x6c21f4265d40e0faull -> 0x3ee1c25f2c9ce286ull
//   Random16/0/0: boundary 0x41fc01b452c91af6ull -> 0xc6936cda82ca4015ull, final_hash 0x6c21f4265d40e0faull -> 0x3ee1c25f2c9ce286ull
//   Random16/1/1: boundary 0xc1bdd941a22efda4ull -> 0xd54109c1c01d45ceull, rows 0xb78d778984de2a69ull -> 0x682f3f78dc824bc8ull, final_hash 0x1cf3ddb390cb09a8ull -> 0xdde93ec35437e7afull
//   Random16/1/0: boundary 0xc1bdd941a22efda4ull -> 0xd54109c1c01d45ceull, final_hash 0x1cf3ddb390cb09a8ull -> 0xdde93ec35437e7afull
//   Random17/0/1: boundary 0xfac00cfdfac618c2ull -> 0x6304fa3c28e07e49ull, rows 0x3d6109a76ec02939ull -> 0xf1ed3675ad25ec11ull, final_hash 0x13fb7b04c7fb87a0ull -> 0xfda9c1caff36448bull
//   Random17/0/0: boundary 0xfac00cfdfac618c2ull -> 0x6304fa3c28e07e49ull, final_hash 0x13fb7b04c7fb87a0ull -> 0xfda9c1caff36448bull
//   Random17/1/1: boundary 0x79760a6773857205ull -> 0x91c41f4b53c60db8ull, rows 0x614389249b75c0c4ull -> 0x4927f647a64a6aa1ull, final_hash 0xea85e6281f4dc72cull -> 0xb386dd8b4f22a827ull
//   Random17/1/0: boundary 0x79760a6773857205ull -> 0x91c41f4b53c60db8ull, final_hash 0xea85e6281f4dc72cull -> 0xb386dd8b4f22a827ull
//   Random18/0/1: boundary 0xe249d7d0fb43cc30ull -> 0x2f90853903ca8075ull, rows 0xdfd317b932f92722ull -> 0x9614b30d8372e1b6ull, final_hash 0x46c43aea526400e2ull -> 0x827427f9640b4e97ull
//   Random18/0/0: boundary 0xe249d7d0fb43cc30ull -> 0x2f90853903ca8075ull, final_hash 0x46c43aea526400e2ull -> 0x827427f9640b4e97ull
//   Random18/1/1: boundary 0x55d6fccae9a2f966ull -> 0xd759ce46e3583dd6ull, rows 0x06733f1f7bbfd8aaull -> 0x4d62656618897636ull, final_hash 0x78865c7fc2f702d4ull -> 0x35a46c04db974779ull
//   Random18/1/0: boundary 0x55d6fccae9a2f966ull -> 0xd759ce46e3583dd6ull, final_hash 0x78865c7fc2f702d4ull -> 0x35a46c04db974779ull
//   Random19/0/1: boundary 0x5a75ef92c1272683ull -> 0x429d9a4cff7068fcull, rows 0x125b2bc9db4016d6ull -> 0xe717295c664e09e9ull, final_hash 0x2311f974778a99b4ull -> 0x04e27e2d65aa1452ull
//   Random19/0/0: boundary 0x5a75ef92c1272683ull -> 0x429d9a4cff7068fcull, final_hash 0x2311f974778a99b4ull -> 0x04e27e2d65aa1452ull
//   Random19/1/1: boundary 0xf3613b0d3b151a50ull -> 0x1e2eaa0ecfeb3392ull, rows 0x50dd65cb17d68460ull -> 0xc850e8283034d833ull, final_hash 0xddbe936d4e0be1d9ull -> 0x88071f404445eb2bull
//   Random19/1/0: boundary 0xf3613b0d3b151a50ull -> 0x1e2eaa0ecfeb3392ull, final_hash 0xddbe936d4e0be1d9ull -> 0x88071f404445eb2bull
//   Random20/0/1: boundary 0xd87ae7800328fc80ull -> 0x8caa054b399b232aull, rows 0x28457d28e1347e95ull -> 0x4fc0f37c9645d067ull, final_hash 0x76f014d4090c5e50ull -> 0x9facee5fae21aa7cull
//   Random20/0/0: boundary 0xd87ae7800328fc80ull -> 0x8caa054b399b232aull, final_hash 0x76f014d4090c5e50ull -> 0x9facee5fae21aa7cull
//   Random20/1/1: boundary 0x9c68d69917793d70ull -> 0x0bed3f4e6ae2ef8full, rows 0xda9b3c31cf1aff65ull -> 0xbc77d10bf614561dull, final_hash 0x2546d46ddd4c3ec8ull -> 0x0d9fbc941287b1cfull
//   Random20/1/0: boundary 0x9c68d69917793d70ull -> 0x0bed3f4e6ae2ef8full, final_hash 0x2546d46ddd4c3ec8ull -> 0x0d9fbc941287b1cfull
//   Random21/0/1: boundary 0x65e7f42742aa9796ull -> 0x546f79d5d3874035ull, rows 0xc31e3b3ef5f04061ull -> 0x57db503858f2c920ull, final_hash 0xdf157f1ca57094d5ull -> 0x6a7c93c51185957aull
//   Random21/0/0: boundary 0x65e7f42742aa9796ull -> 0x546f79d5d3874035ull, final_hash 0xdf157f1ca57094d5ull -> 0x6a7c93c51185957aull
//   Random21/1/1: boundary 0x1f425961da5eb5bdull -> 0x61ab9c4cf365da62ull, rows 0xc595ba0beb082ff5ull -> 0x6034eb0b07bc00b6ull, final_hash 0xa9a07c092e5cbe4aull -> 0x8a67a9fe7abd9c00ull
//   Random21/1/0: boundary 0x1f425961da5eb5bdull -> 0x61ab9c4cf365da62ull, final_hash 0xa9a07c092e5cbe4aull -> 0x8a67a9fe7abd9c00ull
//   Random22/0/1: boundary 0xf55529ea4200864eull -> 0x7264962e97a25a80ull, rows 0x39b1a1e214af1b71ull -> 0x744915b658d1f5d1ull, final_hash 0x7eb096ac19c51be8ull -> 0x1a6bcb392d46b371ull
//   Random22/0/0: boundary 0xf55529ea4200864eull -> 0x7264962e97a25a80ull, final_hash 0x7eb096ac19c51be8ull -> 0x1a6bcb392d46b371ull
//   Random22/1/1: boundary 0x0d2e1d8f45ef15c3ull -> 0x47d74c02fc2519e4ull, rows 0xc4431133ab9f5316ull -> 0x7443f9b7143dacd2ull, final_hash 0x94000240eb396914ull -> 0xa04d40cbbd623427ull
//   Random22/1/0: boundary 0x0d2e1d8f45ef15c3ull -> 0x47d74c02fc2519e4ull, final_hash 0x94000240eb396914ull -> 0xa04d40cbbd623427ull
//   Random23/0/1: boundary 0xdf20c50abfd250a5ull -> 0xfa4d25cb6d9764cbull, rows 0x88e9b334653c5d1bull -> 0xdea9813bde333195ull, final_hash 0x692181ece740f520ull -> 0x5058d81da9e2cf89ull
//   Random23/0/0: boundary 0xdf20c50abfd250a5ull -> 0xfa4d25cb6d9764cbull, final_hash 0x692181ece740f520ull -> 0x5058d81da9e2cf89ull
//   Random23/1/1: boundary 0x5200e99ec0a2cc86ull -> 0xd2626d74d1ddbe27ull, rows 0xdbc166eaee2702e7ull -> 0x55431bc925b28038ull, final_hash 0x3be8e1140524bea0ull -> 0x510aa1745bdba1c7ull
//   Random23/1/0: boundary 0x5200e99ec0a2cc86ull -> 0xd2626d74d1ddbe27ull, final_hash 0x3be8e1140524bea0ull -> 0x510aa1745bdba1c7ull
//   Random24/0/1: boundary 0x0e2723a2532c49bdull -> 0x1972ae0bc903694dull, rows 0x47bc4956ff1981bcull -> 0x2b240d2a365b8703ull, final_hash 0xbc4022cad5d2678dull -> 0x82e72364e836634full
//   Random24/0/0: boundary 0x0e2723a2532c49bdull -> 0x1972ae0bc903694dull, final_hash 0xbc4022cad5d2678dull -> 0x82e72364e836634full
//   Random24/1/1: boundary 0x10b0c163c46253a3ull -> 0x3df4ec3fe0efc36full, rows 0x11b779b250bb8825ull -> 0x8ee35827bfb734d3ull, final_hash 0x16d6323c253a047aull -> 0x521e8d8456c37b6dull
//   Random24/1/0: boundary 0x10b0c163c46253a3ull -> 0x3df4ec3fe0efc36full, final_hash 0x16d6323c253a047aull -> 0x521e8d8456c37b6dull
//   Random25/0/1: boundary 0x85e966b1efffc2d9ull -> 0x34fc7d2dd7c74f50ull, rows 0x630739fcfe5ae730ull -> 0xd5bc5831c840df16ull, final_hash 0x4e6c74a35bffd099ull -> 0x74d22f0254d1d14aull
//   Random25/0/0: boundary 0x85e966b1efffc2d9ull -> 0x34fc7d2dd7c74f50ull, final_hash 0x4e6c74a35bffd099ull -> 0x74d22f0254d1d14aull
//   Random25/1/1: boundary 0x2b3457067a8659c4ull -> 0x2da85270ed8b8e32ull, rows 0x6fc3d6a61b2b441full -> 0xd9976f48a3e5d4d6ull, final_hash 0x24bf05514a48be71ull -> 0xe27506e279646458ull
//   Random25/1/0: boundary 0x2b3457067a8659c4ull -> 0x2da85270ed8b8e32ull, final_hash 0x24bf05514a48be71ull -> 0xe27506e279646458ull
//   Random26/0/1: boundary 0x466cabe128357bc7ull -> 0xf3bbd59278bbf967ull, rows 0x19b737e3e153d627ull -> 0x1bc27907f389539aull, final_hash 0x384bd64ea72fb4ecull -> 0x86792f22105fe886ull
//   Random26/0/0: boundary 0x466cabe128357bc7ull -> 0xf3bbd59278bbf967ull, final_hash 0x384bd64ea72fb4ecull -> 0x86792f22105fe886ull
//   Random26/1/1: boundary 0x48a41c8b150e4acaull -> 0x14e61f95689ec8dfull, rows 0x7ff976c7adad30c9ull -> 0x2117af0b816b84ebull, final_hash 0x9fbbb22f2258f394ull -> 0x32b7fe08ce5005d2ull
//   Random26/1/0: boundary 0x48a41c8b150e4acaull -> 0x14e61f95689ec8dfull, final_hash 0x9fbbb22f2258f394ull -> 0x32b7fe08ce5005d2ull
//   Random27/0/1: boundary 0xe13c1b51c263969eull -> 0x75311b332bc3b546ull, rows 0xc4985ecbd440e079ull -> 0xa06c0a5c0993ce52ull, final_hash 0x78cb4a04dd3e3bbeull -> 0x9806c99ed2cb07fcull
//   Random27/0/0: boundary 0xe13c1b51c263969eull -> 0x75311b332bc3b546ull, final_hash 0x78cb4a04dd3e3bbeull -> 0x9806c99ed2cb07fcull
//   Random27/1/1: boundary 0x059a0e952db0e735ull -> 0x221564757dacff73ull, rows 0xaf82312558447c3cull -> 0xf5686759b991c5f1ull, final_hash 0x13318af2b10abdc8ull -> 0x91aeda18b48beb19ull
//   Random27/1/0: boundary 0x059a0e952db0e735ull -> 0x221564757dacff73ull, final_hash 0x13318af2b10abdc8ull -> 0x91aeda18b48beb19ull
//   Random28/0/1: boundary 0xc47e3d61f7b3dc86ull -> 0x5afaa18295f32ff1ull, rows 0x837ae299c489902bull -> 0xca9c90143f0b6a95ull, final_hash 0xe7d78d05779c99b9ull -> 0xe019b821239c3290ull
//   Random28/0/0: boundary 0xc47e3d61f7b3dc86ull -> 0x5afaa18295f32ff1ull, final_hash 0xe7d78d05779c99b9ull -> 0xe019b821239c3290ull
//   Random28/1/1: boundary 0x0e25d83eb45f6748ull -> 0x6d2667eba32721eeull, rows 0xc7422ca2f5c933a8ull -> 0x3c23578f7764250aull, final_hash 0xd1d952890fe01f6bull -> 0xdb07854a60f415d7ull
//   Random28/1/0: boundary 0x0e25d83eb45f6748ull -> 0x6d2667eba32721eeull, final_hash 0xd1d952890fe01f6bull -> 0xdb07854a60f415d7ull
//   Random29/0/1: boundary 0xd45d1f15ed599c98ull -> 0xd1301252d9b58f96ull, rows 0xe51c3f3e9eb33821ull -> 0xa789410c6a57a22aull, final_hash 0x4451f6b2205d7e11ull -> 0x595deac764871057ull
//   Random29/0/0: boundary 0xd45d1f15ed599c98ull -> 0xd1301252d9b58f96ull, final_hash 0x4451f6b2205d7e11ull -> 0x595deac764871057ull
//   Random29/1/1: boundary 0x106585599aaf1127ull -> 0x1a25b83f5e6fed46ull, rows 0xa54b6f75f20f6c3bull -> 0x85c4d848e014bb3cull, final_hash 0xf117fc9f052fe924ull -> 0x13fb019ad44bec5aull
//   Random29/1/0: boundary 0x106585599aaf1127ull -> 0x1a25b83f5e6fed46ull, final_hash 0xf117fc9f052fe924ull -> 0x13fb019ad44bec5aull
//   Random30/0/1: boundary 0xbd6fdf2ee11f522cull -> 0xa9365ffd65e05a09ull, rows 0x0ef1048e70bdbcaaull -> 0xc88de1ce1dcfafe1ull, final_hash 0x01825618a70d793full -> 0x134c921985714562ull
//   Random30/0/0: boundary 0xbd6fdf2ee11f522cull -> 0xa9365ffd65e05a09ull, final_hash 0x01825618a70d793full -> 0x134c921985714562ull
//   Random30/1/1: boundary 0xae962d3f93cfbdb4ull -> 0x1facc2c1cfd4c971ull, rows 0x062767ebde3e6d67ull -> 0x941084ae8c1b103bull, final_hash 0xe3fdfa3855cffa26ull -> 0xf2973241ae3d2097ull
//   Random30/1/0: boundary 0xae962d3f93cfbdb4ull -> 0x1facc2c1cfd4c971ull, final_hash 0xe3fdfa3855cffa26ull -> 0xf2973241ae3d2097ull
//   Random31/0/1: boundary 0x351f4cff87f23dffull -> 0x8eaa06b36232a908ull, rows 0x00d5ef982a177c39ull -> 0xc98390a9e23599d3ull, final_hash 0x328698fea3a1c566ull -> 0xb86249f3491f97b0ull
//   Random31/0/0: boundary 0x351f4cff87f23dffull -> 0x8eaa06b36232a908ull, final_hash 0x328698fea3a1c566ull -> 0xb86249f3491f97b0ull
//   Random31/1/1: boundary 0x44f284ea7d48f89dull -> 0xf90b0737ee4a025aull, rows 0x3d3cf5c3e2bcf77cull -> 0x09ec11f94ae3f675ull, final_hash 0x7af158bf0533e727ull -> 0xc7f3afe378a05865ull
//   Random31/1/0: boundary 0x44f284ea7d48f89dull -> 0xf90b0737ee4a025aull, final_hash 0x7af158bf0533e727ull -> 0xc7f3afe378a05865ull
//   Random32/0/1: boundary 0x5cda5928257d8c29ull -> 0x32da5eed595ee5b4ull, rows 0x890bc160f9c55797ull -> 0xec4a0ece9475e1d3ull, final_hash 0x43ddb6e16eeeb6ebull -> 0x4b6c0af81cc429f5ull
//   Random32/0/0: boundary 0x5cda5928257d8c29ull -> 0x32da5eed595ee5b4ull, final_hash 0x43ddb6e16eeeb6ebull -> 0x4b6c0af81cc429f5ull
//   Random32/1/1: boundary 0xc0a991ac990da922ull -> 0xe733831f206a336aull, rows 0xdd44e53ccf222547ull -> 0xb4483230298afef5ull, final_hash 0x36cc0ba014ceb644ull -> 0xe6f2b4aa4d8611a1ull
//   Random32/1/0: boundary 0xc0a991ac990da922ull -> 0xe733831f206a336aull, final_hash 0x36cc0ba014ceb644ull -> 0xe6f2b4aa4d8611a1ull
//   Random33/0/1: boundary 0x5e85ba42d9c1842bull -> 0xc70a47f8a53011e5ull, rows 0xf44ae2f04c90d17bull -> 0xd0fd26991c9583c5ull, final_hash 0xb84381e723b2760bull -> 0xbe29a314289e811cull
//   Random33/0/0: boundary 0x5e85ba42d9c1842bull -> 0xc70a47f8a53011e5ull, final_hash 0xb84381e723b2760bull -> 0xbe29a314289e811cull
//   Random33/1/1: boundary 0xf96d89747745cbeeull -> 0x26028452eb411830ull, rows 0x1a65c333da616a80ull -> 0x5c2f2e8de242605bull, final_hash 0x98ed1c6560974e5dull -> 0x1122e3cca5beb09dull
//   Random33/1/0: boundary 0xf96d89747745cbeeull -> 0x26028452eb411830ull, final_hash 0x98ed1c6560974e5dull -> 0x1122e3cca5beb09dull
//   Random34/0/1: boundary 0x530514ecf057f1a3ull -> 0x9191daa7f287cff2ull, rows 0x38b4c0761be2b9d5ull -> 0x1351d75d55b69237ull, final_hash 0x13df4d82a8525485ull -> 0x53efe9facdfed383ull
//   Random34/0/0: boundary 0x530514ecf057f1a3ull -> 0x9191daa7f287cff2ull, final_hash 0x13df4d82a8525485ull -> 0x53efe9facdfed383ull
//   Random34/1/1: boundary 0x8e924b043e50c9faull -> 0xe3bd733dbb7dd142ull, rows 0xff0836eedd61382bull -> 0xcc37232ed176c590ull, final_hash 0x707b652568db11adull -> 0x3c1c21ded8a43a85ull
//   Random34/1/0: boundary 0x8e924b043e50c9faull -> 0xe3bd733dbb7dd142ull, final_hash 0x707b652568db11adull -> 0x3c1c21ded8a43a85ull
//   Random35/0/1: boundary 0xde7f1dbd07f699ebull -> 0xa1dad91ce6005cbbull, rows 0x69d6a6449d989585ull -> 0xac8c4802e8a8b254ull, final_hash 0x82f5d1edf3cab1a1ull -> 0xc8f7b4decfbdeed1ull
//   Random35/0/0: boundary 0xde7f1dbd07f699ebull -> 0xa1dad91ce6005cbbull, final_hash 0x82f5d1edf3cab1a1ull -> 0xc8f7b4decfbdeed1ull
//   Random35/1/1: boundary 0xbe5633d8c32d145cull -> 0x6ce4272e31e5439eull, rows 0xf7de574e8b68d626ull -> 0xf840ac1e5c21e71full, final_hash 0x19afe24ced373259ull -> 0x0020809913835e3dull
//   Random35/1/0: boundary 0xbe5633d8c32d145cull -> 0x6ce4272e31e5439eull, final_hash 0x19afe24ced373259ull -> 0x0020809913835e3dull
//   Random36/0/1: boundary 0xeac1383f4fb063c9ull -> 0xb6ed02402286f1daull, rows 0xc99b7d8795acef57ull -> 0xb93cb982740efaf2ull, final_hash 0xd352b754ee31c9daull -> 0x99b1254e54e63283ull
//   Random36/0/0: boundary 0xeac1383f4fb063c9ull -> 0xb6ed02402286f1daull, final_hash 0xd352b754ee31c9daull -> 0x99b1254e54e63283ull
//   Random36/1/1: boundary 0xe6852926eb00cc00ull -> 0xe4e7726a4db33f47ull, rows 0x9d51842db8c4a8efull -> 0xbbc67cbeef5f3d57ull, final_hash 0xdbf1ceb9708d5329ull -> 0xaf91a8392845aa5aull
//   Random36/1/0: boundary 0xe6852926eb00cc00ull -> 0xe4e7726a4db33f47ull, final_hash 0xdbf1ceb9708d5329ull -> 0xaf91a8392845aa5aull
//   Random37/0/1: boundary 0x1003607a5f8353cbull -> 0xf50f40fe8bb210c2ull, rows 0xa996cdbcd7bab806ull -> 0x6830953a611d9b95ull, final_hash 0x864c9319b1581ddeull -> 0x218cf254fd19cf8aull
//   Random37/0/0: boundary 0x1003607a5f8353cbull -> 0xf50f40fe8bb210c2ull, final_hash 0x864c9319b1581ddeull -> 0x218cf254fd19cf8aull
//   Random37/1/1: boundary 0x15ef436a220846f6ull -> 0x44783e84e44eaf3bull, rows 0xaceace7b1ef6a485ull -> 0x5024d58d139a41c8ull, final_hash 0x124296cec661b644ull -> 0x7d6333767228433aull
//   Random37/1/0: boundary 0x15ef436a220846f6ull -> 0x44783e84e44eaf3bull, final_hash 0x124296cec661b644ull -> 0x7d6333767228433aull
//   Random38/0/1: boundary 0x9e847bc8579e51c1ull -> 0x9b34eab31c08b2e9ull, rows 0x3897c857ec18e67cull -> 0x611d2e69cd985562ull, final_hash 0xf97149ee834c0701ull -> 0xf756c93d8d25c11cull
//   Random38/0/0: boundary 0x9e847bc8579e51c1ull -> 0x9b34eab31c08b2e9ull, final_hash 0xf97149ee834c0701ull -> 0xf756c93d8d25c11cull
//   Random38/1/1: boundary 0xba7d3d0648c0d6bcull -> 0x6b22f5a3ffc931ceull, rows 0xd41a32f73f3f4d83ull -> 0xa60b5a9b3c472885ull, final_hash 0x6ffae2ca77f650e8ull -> 0xf2c798a5bba88d39ull
//   Random38/1/0: boundary 0xba7d3d0648c0d6bcull -> 0x6b22f5a3ffc931ceull, final_hash 0x6ffae2ca77f650e8ull -> 0xf2c798a5bba88d39ull
//   Random39/0/1: boundary 0x9d548b7fb1fdf4adull -> 0x271e3d6676599351ull, rows 0xcbb41e60faa7c837ull -> 0xd43319fbe54e5588ull, final_hash 0xaf332a035d930716ull -> 0xbbf808ba5ac7b67eull
//   Random39/0/0: boundary 0x9d548b7fb1fdf4adull -> 0x271e3d6676599351ull, final_hash 0xaf332a035d930716ull -> 0xbbf808ba5ac7b67eull
//   Random39/1/1: boundary 0xa259281d87257741ull -> 0x4b1fcedefee60801ull, rows 0xdc0684cb8ccc6236ull -> 0xd3eb60fe967c52eeull, final_hash 0x218d121b31d456e8ull -> 0x6842fdc2e3fbde5dull
//   Random39/1/0: boundary 0xa259281d87257741ull -> 0x4b1fcedefee60801ull, final_hash 0x218d121b31d456e8ull -> 0x6842fdc2e3fbde5dull
//   Random40/0/1: boundary 0xad248e406624945full -> 0x246be525b446fce2ull, rows 0x3d54cb6ef8fb231dull -> 0x9d244e811d5ca386ull, final_hash 0xae6a8c99f328998aull -> 0x933f71890476b2bbull
//   Random40/0/0: boundary 0xad248e406624945full -> 0x246be525b446fce2ull, final_hash 0xae6a8c99f328998aull -> 0x933f71890476b2bbull
//   Random40/1/1: boundary 0xebfdf5c6313eb35cull -> 0x04841e1d0f981de5ull, rows 0x226a5179617d4724ull -> 0xc3ce4c5ae0eef6cdull, final_hash 0x528178f872eac4feull -> 0x41541580ac45b572ull
//   Random40/1/0: boundary 0xebfdf5c6313eb35cull -> 0x04841e1d0f981de5ull, final_hash 0x528178f872eac4feull -> 0x41541580ac45b572ull
//   Random41/0/1: boundary 0x3788b7f257b2fb92ull -> 0x01aece7db4fb0866ull, rows 0x5f571ccd29c974a5ull -> 0x1b30dc30f66b89bcull, final_hash 0xe8e8bbff74475dacull -> 0x691121b701b14a94ull
//   Random41/0/0: boundary 0x3788b7f257b2fb92ull -> 0x01aece7db4fb0866ull, final_hash 0xe8e8bbff74475dacull -> 0x691121b701b14a94ull
//   Random41/1/1: boundary 0x2b549e2cb695b00cull -> 0x6a009217c0648447ull, rows 0x1ba5dea95b1bfd37ull -> 0x94eeabc325d68785ull, final_hash 0xdcb155b4d707118bull -> 0x29d310f0bf1d7a89ull
//   Random41/1/0: boundary 0x2b549e2cb695b00cull -> 0x6a009217c0648447ull, final_hash 0xdcb155b4d707118bull -> 0x29d310f0bf1d7a89ull
//   Random42/0/1: boundary 0xed3806bedaac6377ull -> 0xa3de44c07792cd0dull, rows 0x9c6622dda2639df5ull -> 0x312360cab7efe78cull, final_hash 0x694b7970a92d8de0ull -> 0xd5c7b24ea3676694ull
//   Random42/0/0: boundary 0xed3806bedaac6377ull -> 0xa3de44c07792cd0dull, final_hash 0x694b7970a92d8de0ull -> 0xd5c7b24ea3676694ull
//   Random42/1/1: boundary 0x1fd240ea218f7a52ull -> 0x37deeaf18300c441ull, rows 0x35e13c7e71b937f9ull -> 0xe63e3be578eeae99ull, final_hash 0x04fd77b73748edc9ull -> 0xa3fed64ce5a4b1f9ull
//   Random42/1/0: boundary 0x1fd240ea218f7a52ull -> 0x37deeaf18300c441ull, final_hash 0x04fd77b73748edc9ull -> 0xa3fed64ce5a4b1f9ull
//   Random43/0/1: boundary 0xb7b4ed0a2fcbd8e6ull -> 0x5747aa51601a3eb4ull, rows 0xf25e2b35f033fa04ull -> 0x0393291d68d0b886ull, final_hash 0x4b34fc0debfcdc0full -> 0xeb9aef460c2a6b69ull
//   Random43/0/0: boundary 0xb7b4ed0a2fcbd8e6ull -> 0x5747aa51601a3eb4ull, final_hash 0x4b34fc0debfcdc0full -> 0xeb9aef460c2a6b69ull
//   Random43/1/1: boundary 0x8b7cbb2d53d4f3d1ull -> 0xbd7f8047e9badaf6ull, rows 0xef94d02971fd8df7ull -> 0x0564d66280f05c3eull, final_hash 0x5cc74085ab2e9cfcull -> 0x0584f3141a2ac711ull
//   Random43/1/0: boundary 0x8b7cbb2d53d4f3d1ull -> 0xbd7f8047e9badaf6ull, final_hash 0x5cc74085ab2e9cfcull -> 0x0584f3141a2ac711ull
//   Random44/0/1: boundary 0xd78e476991194014ull -> 0x40302399ca38ec05ull, rows 0xdb391f42efbf1389ull -> 0x4bdc4b7a1c4ca040ull, final_hash 0xf0f20af42305c1edull -> 0x55eec4db28687678ull
//   Random44/0/0: boundary 0xd78e476991194014ull -> 0x40302399ca38ec05ull, final_hash 0xf0f20af42305c1edull -> 0x55eec4db28687678ull
//   Random44/1/1: boundary 0x1200c3c4015ac19dull -> 0xb8a256af96ab69efull, rows 0x7628621da4f01c15ull -> 0xf56d5278e6ece7caull, final_hash 0x95de750495e4397eull -> 0x49bc82761efd9785ull
//   Random44/1/0: boundary 0x1200c3c4015ac19dull -> 0xb8a256af96ab69efull, final_hash 0x95de750495e4397eull -> 0x49bc82761efd9785ull
//   Random45/0/1: boundary 0xcc1cc6b165de2447ull -> 0x5003dc20b29834deull, rows 0x545d5101b7112b07ull -> 0x4a0e4313ca23913aull, final_hash 0xb19cfff99195e50aull -> 0x04738375938345ecull
//   Random45/0/0: boundary 0xcc1cc6b165de2447ull -> 0x5003dc20b29834deull, final_hash 0xb19cfff99195e50aull -> 0x04738375938345ecull
//   Random45/1/1: boundary 0x4c54227867ae9bbbull -> 0xe533a1889b12d640ull, rows 0xe16493ad341fad02ull -> 0xcbd7ba3dcaa84472ull, final_hash 0x222bca1653cca5cdull -> 0x25f9884b53794cfbull
//   Random45/1/0: boundary 0x4c54227867ae9bbbull -> 0xe533a1889b12d640ull, final_hash 0x222bca1653cca5cdull -> 0x25f9884b53794cfbull
//   Random46/0/1: boundary 0xc9393c45f658137dull -> 0xf293162843324a42ull, rows 0xab1881781ed2dcddull -> 0x2fe9f58c05bd5391ull, final_hash 0xbf69c8b4a2e01a44ull -> 0x138273f0186f99a8ull
//   Random46/0/0: boundary 0xc9393c45f658137dull -> 0xf293162843324a42ull, final_hash 0xbf69c8b4a2e01a44ull -> 0x138273f0186f99a8ull
//   Random46/1/1: boundary 0xc1386f7bc3d58c46ull -> 0x5c518c7c16ad6eb9ull, rows 0x5a7e1996ab8d2f67ull -> 0x7114f97576e05de1ull, final_hash 0xfbf0e8931704bcdaull -> 0x02c866a863d14e29ull
//   Random46/1/0: boundary 0xc1386f7bc3d58c46ull -> 0x5c518c7c16ad6eb9ull, final_hash 0xfbf0e8931704bcdaull -> 0x02c866a863d14e29ull
//   Random47/0/1: boundary 0x9c597748efab97fbull -> 0xeb703ef1728b8316ull, rows 0xe015a111bdafe05full -> 0xcf65482f5b03def1ull, final_hash 0x52d52f80fc7ac8d6ull -> 0x6d733b355b0b4883ull
//   Random47/0/0: boundary 0x9c597748efab97fbull -> 0xeb703ef1728b8316ull, final_hash 0x52d52f80fc7ac8d6ull -> 0x6d733b355b0b4883ull
//   Random47/1/1: boundary 0xf7197b03df006669ull -> 0x25be4848720c17deull, rows 0x2f8f2e1a415c18ccull -> 0xb3c87f095d3d086dull, final_hash 0xbeba43572abe107cull -> 0xc9b10c1db4c2a51aull
//   Random47/1/0: boundary 0xf7197b03df006669ull -> 0x25be4848720c17deull, final_hash 0xbeba43572abe107cull -> 0xc9b10c1db4c2a51aull
//   Random48/0/1: boundary 0x1f1f97e40e739c61ull -> 0xd305a0f9d0984075ull, rows 0xb7b9ec26cf4794bbull -> 0x8ffcf510dfc7a24bull, final_hash 0xb4798af50cf3f648ull -> 0x840184ac798a5de2ull
//   Random48/0/0: boundary 0x1f1f97e40e739c61ull -> 0xd305a0f9d0984075ull, final_hash 0xb4798af50cf3f648ull -> 0x840184ac798a5de2ull
//   Random48/1/1: boundary 0x890a1e21d9208244ull -> 0x0630c1ad99e83057ull, rows 0x57fee585d5ff2aa6ull -> 0x37e26f78b1f4e325ull, final_hash 0xb95a18c6b589114dull -> 0x1969d9a52bdd51c2ull
//   Random48/1/0: boundary 0x890a1e21d9208244ull -> 0x0630c1ad99e83057ull, final_hash 0xb95a18c6b589114dull -> 0x1969d9a52bdd51c2ull
// expectation corrected (revival candidate retention, 10 values), because revival tracking now keeps the first re-issue of each revival candidate instead of every one (revival candidate retention): more retired exit legs are erased, and the v4 fold reads the retained rows beside the erased-row count and digest; this host projects one fixed execution hash, so the continuation does not enter; the trades, the trade digest and the three counts did not move; harvested with its switch on this tree; the tree before the correction reproduces every old pin:
//   CalcOnFills/0/1: boundary 0xfcdb5c78d844c1fdull -> 0xf4ba5f0c197f016eull, rows 0x8fce931c6789b396ull -> 0x06eeb2b1f4958e7aull, final_hash 0xfe5dc3ec475477d9ull -> 0xd27b26b32d137ec9ull
//   CalcOnFills/0/0: boundary 0xfcdb5c78d844c1fdull -> 0xf4ba5f0c197f016eull, final_hash 0xfe5dc3ec475477d9ull -> 0xd27b26b32d137ec9ull
//   CalcOnFills/1/1: boundary 0x8ae0abb767b7b0bbull -> 0xd69e36869ed8b309ull, rows 0x0b03280df257cee7ull -> 0xa48ec14c088a0fd9ull, final_hash 0xcd17129763baf911ull -> 0x18c7c13cfd36a5e9ull
//   CalcOnFills/1/0: boundary 0x8ae0abb767b7b0bbull -> 0xd69e36869ed8b309ull, final_hash 0xcd17129763baf911ull -> 0x18c7c13cfd36a5e9ull
// expectation corrected (v19-D, 145 values), because v19-D keeps fewer retired rows and folds a bracket family's erased members behind a retained one as runs (pineforge-source-adapter/v4: K1 releases a current-cycle leg the revival's superseded test answers for; BracketRoster parks); this host projects one fixed execution hash, so the continuation does not enter; the trades, the trade digest and the three counts did not move; harvested with the TU's own switch on this tree (r5/v19-d):
//   DeclinedReversal/0/1: boundary 0x4261900d11067be0ull -> 0xd0083ac2e7a9723eull, rows 0x0e153d0a5a977c02ull -> 0x8567c0614fd76d26ull, final_hash 0xc97b9757bb1149e5ull -> 0x8f1c4a1a41f5a3bcull
//   DeclinedReversal/0/0: boundary 0x4261900d11067be0ull -> 0xd0083ac2e7a9723eull, final_hash 0xc97b9757bb1149e5ull -> 0x8f1c4a1a41f5a3bcull
//   DeclinedReversal/1/1: boundary 0xae41af895aa1b10full -> 0x0fd76da84e65f1c0ull, rows 0x79084294eee2429aull -> 0x1eb7bc54208e0534ull, final_hash 0xb0669ffe8f0e2a01ull -> 0x22d70277dc1fc0a4ull
//   DeclinedReversal/1/0: boundary 0xae41af895aa1b10full -> 0x0fd76da84e65f1c0ull, final_hash 0xb0669ffe8f0e2a01ull -> 0x22d70277dc1fc0a4ull
//   CalcOnFills/0/1: boundary 0xf4ba5f0c197f016eull -> 0xdd17a201bb4d06b2ull, rows 0x06eeb2b1f4958e7aull -> 0x52de59217319fd8aull, final_hash 0xd27b26b32d137ec9ull -> 0xfe5dc3ec475477d9ull
//   CalcOnFills/0/0: boundary 0xf4ba5f0c197f016eull -> 0xdd17a201bb4d06b2ull, final_hash 0xd27b26b32d137ec9ull -> 0xfe5dc3ec475477d9ull
//   CalcOnFills/1/1: boundary 0xd69e36869ed8b309ull -> 0xaa733db98dd5e688ull, rows 0xa48ec14c088a0fd9ull -> 0x07c506ff68fc1a7bull, final_hash 0x18c7c13cfd36a5e9ull -> 0xcd17129763baf911ull
//   CalcOnFills/1/0: boundary 0xd69e36869ed8b309ull -> 0xaa733db98dd5e688ull, final_hash 0x18c7c13cfd36a5e9ull -> 0xcd17129763baf911ull
//   CloseOrders/0/1: boundary 0x11242155751e54f3ull -> 0x31b0c8d9e01f772full, rows 0x49267a5dd6a221c1ull -> 0x09c999edd76d4fdaull
//   CloseOrders/0/0: boundary 0x11242155751e54f3ull -> 0x31b0c8d9e01f772full
//   CloseOrders/1/1: boundary 0xb4ba8101e18b4baeull -> 0xf65b916be995d95full, rows 0x25941e4f7062f84bull -> 0x755bccd5cafc099eull
//   CloseOrders/1/0: boundary 0xb4ba8101e18b4baeull -> 0xf65b916be995d95full
//   Stream/0/1: boundary 0xc15d422469fc217full -> 0xb558b6c7840b2228ull, rows 0x424b81514797c8b8ull -> 0x34ad20d2694b5c4eull
//   Stream/0/0: boundary 0xc15d422469fc217full -> 0xb558b6c7840b2228ull
//   Random03/0/1: boundary 0x1058a57a23480c81ull -> 0x4de9d3289f070b10ull, rows 0xc3e663e104e7a7ccull -> 0xc623f8fada361795ull, final_hash 0x84c305db789fc12bull -> 0xbc66b161650e945aull
//   Random03/0/0: boundary 0x1058a57a23480c81ull -> 0x4de9d3289f070b10ull, final_hash 0x84c305db789fc12bull -> 0xbc66b161650e945aull
//   Random03/1/1: boundary 0x7342e439906b6b8eull -> 0x74c92954e88611faull, rows 0x94231d2d60e49098ull -> 0xff0a6422eb94899eull, final_hash 0xfe7cab3757c85231ull -> 0x66e224895c00a770ull
//   Random03/1/0: boundary 0x7342e439906b6b8eull -> 0x74c92954e88611faull, final_hash 0xfe7cab3757c85231ull -> 0x66e224895c00a770ull
//   Random06/0/1: boundary 0x2a682a4ea3dcae53ull -> 0x2bfc102809cb61b6ull, rows 0x1859b011dfeed652ull -> 0xe71623e0f3912192ull
//   Random06/0/0: boundary 0x2a682a4ea3dcae53ull -> 0x2bfc102809cb61b6ull
//   Random06/1/1: boundary 0xcfa38c06a6347474ull -> 0xe00ef146710c5f72ull, rows 0x14e300d8b24c6c40ull -> 0xf468c8529e501c5full
//   Random06/1/0: boundary 0xcfa38c06a6347474ull -> 0xe00ef146710c5f72ull
//   Random07/0/1: boundary 0xa97e5a85a99d870full -> 0x4a60ce0b1c4fb021ull, rows 0x232efbe10e5b744dull -> 0xd3043f597a7a6f7eull, final_hash 0xc1850e436ab19a88ull -> 0xbfd9ebdfdd9a9abbull
//   Random07/0/0: boundary 0xa97e5a85a99d870full -> 0x4a60ce0b1c4fb021ull, final_hash 0xc1850e436ab19a88ull -> 0xbfd9ebdfdd9a9abbull
//   Random07/1/1: boundary 0xc6df3016ec6c9491ull -> 0x8f487efcaf6960daull, rows 0x2f8088fa08ed52bdull -> 0x9ddf86f7c192467bull, final_hash 0x24806c18caab7670ull -> 0xb858f3c326ae5bebull
//   Random07/1/0: boundary 0xc6df3016ec6c9491ull -> 0x8f487efcaf6960daull, final_hash 0x24806c18caab7670ull -> 0xb858f3c326ae5bebull
//   Random12/0/1: boundary 0xc3249ab4cf05233bull -> 0x3d418ef44da4cd2eull, rows 0xf9f7de7a15130b6cull -> 0xe892e674e3e6e0caull, final_hash 0x39560e1c6a315bbdull -> 0x4e9bd726c9f377b7ull
//   Random12/0/0: boundary 0xc3249ab4cf05233bull -> 0x3d418ef44da4cd2eull, final_hash 0x39560e1c6a315bbdull -> 0x4e9bd726c9f377b7ull
//   Random12/1/1: boundary 0x4ac8b5d9d42b86f5ull -> 0x1fc620580d6c6a8cull, rows 0xb525118494281087ull -> 0xba2f51ae1c4ffcaeull, final_hash 0x322ae8f4196b3e75ull -> 0x5209c01b2d9075bbull
//   Random12/1/0: boundary 0x4ac8b5d9d42b86f5ull -> 0x1fc620580d6c6a8cull, final_hash 0x322ae8f4196b3e75ull -> 0x5209c01b2d9075bbull
//   Random14/0/1: boundary 0x3bc54d3dda74eed1ull -> 0x1bc30bb176abfe75ull, rows 0x39e24e8c4c0cf5e8ull -> 0x38ac385d83173e6dull, final_hash 0x4da290343bef0430ull -> 0x240563decf410a07ull
//   Random14/0/0: boundary 0x3bc54d3dda74eed1ull -> 0x1bc30bb176abfe75ull, final_hash 0x4da290343bef0430ull -> 0x240563decf410a07ull
//   Random14/1/1: boundary 0x082506120a682f91ull -> 0xf70698eaf69fe0f7ull, rows 0xa87115943d8a4576ull -> 0x32373b160f2cb0a4ull, final_hash 0xaf54857aebe2069eull -> 0x2a207608d53d6e31ull
//   Random14/1/0: boundary 0x082506120a682f91ull -> 0xf70698eaf69fe0f7ull, final_hash 0xaf54857aebe2069eull -> 0x2a207608d53d6e31ull
//   Random16/0/1: boundary 0xc6936cda82ca4015ull -> 0x41c794238409bacbull, rows 0x92ab4831c042bfa2ull -> 0xe3000785740c45c4ull, final_hash 0x3ee1c25f2c9ce286ull -> 0xdbb1c1b8835a2f52ull
//   Random16/0/0: boundary 0xc6936cda82ca4015ull -> 0x41c794238409bacbull, final_hash 0x3ee1c25f2c9ce286ull -> 0xdbb1c1b8835a2f52ull
//   Random16/1/1: boundary 0xd54109c1c01d45ceull -> 0xb469144e85e0a627ull, rows 0x682f3f78dc824bc8ull -> 0x5adace02ce0745bcull, final_hash 0xdde93ec35437e7afull -> 0xd6a03051ba6c30efull
//   Random16/1/0: boundary 0xd54109c1c01d45ceull -> 0xb469144e85e0a627ull, final_hash 0xdde93ec35437e7afull -> 0xd6a03051ba6c30efull
//   Random19/0/1: boundary 0x429d9a4cff7068fcull -> 0x0829e86674bb90a3ull, rows 0xe717295c664e09e9ull -> 0x0c808692940a05a0ull, final_hash 0x04e27e2d65aa1452ull -> 0x26e403c4671fad9full
//   Random19/0/0: boundary 0x429d9a4cff7068fcull -> 0x0829e86674bb90a3ull, final_hash 0x04e27e2d65aa1452ull -> 0x26e403c4671fad9full
//   Random19/1/1: boundary 0x1e2eaa0ecfeb3392ull -> 0x62aea0c1de6a6c13ull, rows 0xc850e8283034d833ull -> 0xf4f4a620ee4a7ab5ull, final_hash 0x88071f404445eb2bull -> 0xb4aa06caa7722a48ull
//   Random19/1/0: boundary 0x1e2eaa0ecfeb3392ull -> 0x62aea0c1de6a6c13ull, final_hash 0x88071f404445eb2bull -> 0xb4aa06caa7722a48ull
//   Random25/0/1: boundary 0x34fc7d2dd7c74f50ull -> 0x5fde9097294eff95ull, rows 0xd5bc5831c840df16ull -> 0xeb739137b8b09c27ull
//   Random25/0/0: boundary 0x34fc7d2dd7c74f50ull -> 0x5fde9097294eff95ull
//   Random25/1/1: boundary 0x2da85270ed8b8e32ull -> 0x61de85290b80e276ull, rows 0xd9976f48a3e5d4d6ull -> 0x3e2dace4bb30d118ull
//   Random25/1/0: boundary 0x2da85270ed8b8e32ull -> 0x61de85290b80e276ull
//   Random27/0/1: boundary 0x75311b332bc3b546ull -> 0x053cfa54c61f3bd4ull, rows 0xa06c0a5c0993ce52ull -> 0x49d4da1649eefffbull, final_hash 0x9806c99ed2cb07fcull -> 0x2b62c8cc0129f74cull
//   Random27/0/0: boundary 0x75311b332bc3b546ull -> 0x053cfa54c61f3bd4ull, final_hash 0x9806c99ed2cb07fcull -> 0x2b62c8cc0129f74cull
//   Random27/1/1: boundary 0x221564757dacff73ull -> 0x26f99a57bee85343ull, rows 0xf5686759b991c5f1ull -> 0x4ff364a8de81f569ull, final_hash 0x91aeda18b48beb19ull -> 0xd48238aab27e8f44ull
//   Random27/1/0: boundary 0x221564757dacff73ull -> 0x26f99a57bee85343ull, final_hash 0x91aeda18b48beb19ull -> 0xd48238aab27e8f44ull
//   Random33/0/1: boundary 0xc70a47f8a53011e5ull -> 0x33bf503af7204823ull, rows 0xd0fd26991c9583c5ull -> 0x39a8de40423427d1ull
//   Random33/0/0: boundary 0xc70a47f8a53011e5ull -> 0x33bf503af7204823ull
//   Random33/1/1: boundary 0x26028452eb411830ull -> 0x7f150e22e1c3c861ull, rows 0x5c2f2e8de242605bull -> 0xda9af32172dac1a4ull
//   Random33/1/0: boundary 0x26028452eb411830ull -> 0x7f150e22e1c3c861ull
//   Random42/0/1: boundary 0xa3de44c07792cd0dull -> 0x983f3224390b3aa8ull, rows 0x312360cab7efe78cull -> 0xdd47cc8bbcfac978ull
//   Random42/0/0: boundary 0xa3de44c07792cd0dull -> 0x983f3224390b3aa8ull
//   Random42/1/1: boundary 0x37deeaf18300c441ull -> 0x5391d71c90732f54ull, rows 0xe63e3be578eeae99ull -> 0x95d22736dbced96dull
//   Random42/1/0: boundary 0x37deeaf18300c441ull -> 0x5391d71c90732f54ull
//   Random43/0/1: boundary 0x5747aa51601a3eb4ull -> 0x3721d2c0c27485e6ull, rows 0x0393291d68d0b886ull -> 0x83e3892349cf9593ull
//   Random43/0/0: boundary 0x5747aa51601a3eb4ull -> 0x3721d2c0c27485e6ull
//   Random43/1/1: boundary 0xbd7f8047e9badaf6ull -> 0x38e80c0ff09bd6efull, rows 0x0564d66280f05c3eull -> 0xb48d33783f27e610ull
//   Random43/1/0: boundary 0xbd7f8047e9badaf6ull -> 0x38e80c0ff09bd6efull
//   Random45/0/1: boundary 0x5003dc20b29834deull -> 0x2c707948f442e0a5ull, rows 0x4a0e4313ca23913aull -> 0xe0be91403cc03881ull, final_hash 0x04738375938345ecull -> 0x49b18e779e62a8fbull
//   Random45/0/0: boundary 0x5003dc20b29834deull -> 0x2c707948f442e0a5ull, final_hash 0x04738375938345ecull -> 0x49b18e779e62a8fbull
//   Random45/1/1: boundary 0xe533a1889b12d640ull -> 0x8c2ae0a418e236daull, rows 0xcbd7ba3dcaa84472ull -> 0xe32f963f031175d8ull, final_hash 0x25f9884b53794cfbull -> 0x6fe2fe4de0b41257ull
//   Random45/1/0: boundary 0xe533a1889b12d640ull -> 0x8c2ae0a418e236daull, final_hash 0x25f9884b53794cfbull -> 0x6fe2fe4de0b41257ull
//   Random48/0/1: boundary 0xd305a0f9d0984075ull -> 0xd0c92fe6fc290e0bull, rows 0x8ffcf510dfc7a24bull -> 0x0af2126a53f8f7b9ull
//   Random48/0/0: boundary 0xd305a0f9d0984075ull -> 0xd0c92fe6fc290e0bull
//   Random48/1/1: boundary 0x0630c1ad99e83057ull -> 0xd39f4122a0d0a91dull, rows 0x37e26f78b1f4e325ull -> 0xd439da8c48c337ddull
//   Random48/1/0: boundary 0x0630c1ad99e83057ull -> 0xd39f4122a0d0a91dull
// expectation corrected (adapter hash cleanup, 680 values), because adapter hash cleanup moves the Pine hash values once, inside v19: the dead PineExecutionAdapter::path_order_ no longer folds into pineforge-source-adapter/v4, a script cancel retires every leg of each exit it names and the kernel lets a withdrawn leg go, and an origin that can no longer be bound leaves its kernel cohort roster; this host projects one fixed execution hash, so the continuation does not enter; the trades, the trade digest and the three counts did not move; harvested with this TU's harvest switch against main 91d65ad6 (every old pin reproduced) and the corrected tree:
//   Quiet/0/1: boundary 0xc1c15d580d2b91ddull -> 0x1c2b2e37a44f6877ull, rows 0x6f2ef9fb0f46bdb6ull -> 0x81799b58f0e052b1ull, final_hash 0xfd89dcb68ffd9f6full -> 0xe0aa4c0240939bcfull
//   Quiet/0/0: boundary 0xc1c15d580d2b91ddull -> 0x1c2b2e37a44f6877ull, final_hash 0xfd89dcb68ffd9f6full -> 0xe0aa4c0240939bcfull
//   Quiet/1/1: boundary 0x25925b8843f8c940ull -> 0x0a542471817c0616ull, rows 0x3f01d574c39a983full -> 0x4210b9ca5a7d77e6ull, final_hash 0x08472c64f2a3b409ull -> 0x2e91db500a83cbe9ull
//   Quiet/1/0: boundary 0x25925b8843f8c940ull -> 0x0a542471817c0616ull, final_hash 0x08472c64f2a3b409ull -> 0x2e91db500a83cbe9ull
//   HoldLongFull/0/1: boundary 0xf7ee6fe81728a11eull -> 0xbb82b8cd85ffaae1ull, rows 0x245fab3eff4d7559ull -> 0xae96abef4356f11full, final_hash 0x68a09e458dc41ed9ull -> 0xbe87239166611559ull
//   HoldLongFull/0/0: boundary 0xf7ee6fe81728a11eull -> 0xbb82b8cd85ffaae1ull, final_hash 0x68a09e458dc41ed9ull -> 0xbe87239166611559ull
//   HoldLongFull/1/1: boundary 0x74ba83122973ae7bull -> 0x83f82e6a0b0a5677ull, rows 0xa773cd9e004bc143ull -> 0x7700c6fdca38234full, final_hash 0xf7d8d3d0b26bcfb1ull -> 0xb6f097b6a6318731ull
//   HoldLongFull/1/0: boundary 0x74ba83122973ae7bull -> 0x83f82e6a0b0a5677ull, final_hash 0xf7d8d3d0b26bcfb1ull -> 0xb6f097b6a6318731ull
//   MarginCalls/0/1: boundary 0xf01f77fadacf9b1bull -> 0x3633b5fd46e3ee1eull, rows 0x720c4e8e6c1151d7ull -> 0x35e47773037c0f4dull, final_hash 0x1423cb11eff138efull -> 0x64d4054219e25f2full
//   MarginCalls/0/0: boundary 0xf01f77fadacf9b1bull -> 0x3633b5fd46e3ee1eull, final_hash 0x1423cb11eff138efull -> 0x64d4054219e25f2full
//   MarginCalls/1/1: boundary 0x04552ef5dd6b0248ull -> 0x96ca6ef83164c685ull, rows 0x34a90870ea8ff4dfull -> 0x4b1bc134021b04cbull, final_hash 0x39b0b7d450ea1d23ull -> 0xc10c1fc9e88e7c23ull
//   MarginCalls/1/0: boundary 0x04552ef5dd6b0248ull -> 0x96ca6ef83164c685ull, final_hash 0x39b0b7d450ea1d23ull -> 0xc10c1fc9e88e7c23ull
//   MarginCallCycles/0/1: boundary 0xe517ae23a9d9cd84ull -> 0x38656d5e12929625ull, rows 0x09d31e44e56049a0ull -> 0x5c4aa443e8e76ef9ull, final_hash 0xd6e5d9e3761d70f7ull -> 0x55f80f5340e670b7ull
//   MarginCallCycles/0/0: boundary 0xe517ae23a9d9cd84ull -> 0x38656d5e12929625ull, final_hash 0xd6e5d9e3761d70f7ull -> 0x55f80f5340e670b7ull
//   MarginCallCycles/1/1: boundary 0x74fb06c3e47e091eull -> 0xc969906a8f7b57bbull, rows 0x3015bbe850ee059dull -> 0x67e6e63eb71a661cull, final_hash 0x1a3d548af01065b8ull -> 0x8e9e930063b52698ull
//   MarginCallCycles/1/0: boundary 0x74fb06c3e47e091eull -> 0xc969906a8f7b57bbull, final_hash 0x1a3d548af01065b8ull -> 0x8e9e930063b52698ull
//   Bracket/0/1: boundary 0xad121243d42812f0ull -> 0x5ceffdf162a625baull, rows 0xc34f99dbe945355dull -> 0x2c0b9b25e51c3426ull, final_hash 0xe393d0e31b6c86dbull -> 0xb62be9f335a690fbull
//   Bracket/0/0: boundary 0xad121243d42812f0ull -> 0x5ceffdf162a625baull, final_hash 0xe393d0e31b6c86dbull -> 0xb62be9f335a690fbull
//   Bracket/1/1: boundary 0x42b52abab2bf3209ull -> 0x53093fd52be58e6aull, rows 0xee291f58ffb7864dull -> 0x26c6fc455e7a9e3full, final_hash 0xa953041c662027b9ull -> 0x2fbb7d2d1228c959ull
//   Bracket/1/0: boundary 0x42b52abab2bf3209ull -> 0x53093fd52be58e6aull, final_hash 0xa953041c662027b9ull -> 0x2fbb7d2d1228c959ull
//   Trail/0/1: boundary 0x38951256c0c8ae91ull -> 0x5211ba6f22808f15ull, rows 0x630e44444886533full -> 0x5fd4f2baecf12c67ull, final_hash 0x0a3d59197f3fbeeeull -> 0x1ca55654b8ff3a6eull
//   Trail/0/0: boundary 0x38951256c0c8ae91ull -> 0x5211ba6f22808f15ull, final_hash 0x0a3d59197f3fbeeeull -> 0x1ca55654b8ff3a6eull
//   Trail/1/1: boundary 0x85f94fedc6115fe3ull -> 0x596611dc371ff159ull, rows 0x100ea0b5c2385430ull -> 0x5ebc78f3f36b3da8ull, final_hash 0x913d53654651ef64ull -> 0x2d3ea22c1cd861e4ull
//   Trail/1/0: boundary 0x85f94fedc6115fe3ull -> 0x596611dc371ff159ull, final_hash 0x913d53654651ef64ull -> 0x2d3ea22c1cd861e4ull
//   DualStops/0/1: boundary 0xbe6893046a46cb96ull -> 0xf53e1aa110098577ull, rows 0x95b5ee2aec79ec7cull -> 0xa45979a387e09947ull, final_hash 0x3ebb8ec1e50f9ed1ull -> 0x9d20a3a0e3c4b991ull
//   DualStops/0/0: boundary 0xbe6893046a46cb96ull -> 0xf53e1aa110098577ull, final_hash 0x3ebb8ec1e50f9ed1ull -> 0x9d20a3a0e3c4b991ull
//   DualStops/1/1: boundary 0xebbf122a6c461306ull -> 0xd56451041c2c2c4full, rows 0xb4bc6d57975026c4ull -> 0x3525fdbfa98d36bcull, final_hash 0x7ee6f826d7537cc1ull -> 0x0e2c1cdfb96b6301ull
//   DualStops/1/0: boundary 0xebbf122a6c461306ull -> 0xd56451041c2c2c4full, final_hash 0x7ee6f826d7537cc1ull -> 0x0e2c1cdfb96b6301ull
//   InvertedStops/0/1: boundary 0x049f870d696c86d6ull -> 0xa3daa491b43f22e9ull, rows 0x6c97ddc3cc3bc830ull -> 0x054c4b8ef1709dc3ull, final_hash 0x92d980a9427423eeull -> 0x056329caffb5a22eull
//   InvertedStops/0/0: boundary 0x049f870d696c86d6ull -> 0xa3daa491b43f22e9ull, final_hash 0x92d980a9427423eeull -> 0x056329caffb5a22eull
//   InvertedStops/1/1: boundary 0x77643e8c893982c3ull -> 0x9b50fac734e90657ull, rows 0xfaede1fa4ce13f90ull -> 0x2d65179a434eebf0ull, final_hash 0x18c13857d9dfa263ull -> 0xab655e08a941e123ull
//   InvertedStops/1/0: boundary 0x77643e8c893982c3ull -> 0x9b50fac734e90657ull, final_hash 0x18c13857d9dfa263ull -> 0xab655e08a941e123ull
//   PendingParent/0/1: boundary 0x6721cf5983214d9eull -> 0x47212775031c61c2ull, rows 0xc139da1140ad7563ull -> 0xfd5dbde93e8d520aull, final_hash 0xab2eaed98b0f009aull -> 0xe74974df53ef097aull
//   PendingParent/0/0: boundary 0x6721cf5983214d9eull -> 0x47212775031c61c2ull, final_hash 0xab2eaed98b0f009aull -> 0xe74974df53ef097aull
//   PendingParent/1/1: boundary 0x298f49712d4af19aull -> 0x08f4fa130f86a0daull, rows 0xa624ebd2d2ec64a5ull -> 0xbd725b4c1d8be787ull, final_hash 0x660fa440f23c5696ull -> 0x27cdc3dedee10a56ull
//   PendingParent/1/0: boundary 0x298f49712d4af19aull -> 0x08f4fa130f86a0daull, final_hash 0x660fa440f23c5696ull -> 0x27cdc3dedee10a56ull
//   GappedAdd/0/1: boundary 0x801838fc90033739ull -> 0x8bd71987fffc51e9ull, rows 0x8259b732e34ac913ull -> 0x42f9dd5f352155d8ull, final_hash 0x58b9e653d25a4647ull -> 0xaa98c069e5a019a7ull
//   GappedAdd/0/0: boundary 0x801838fc90033739ull -> 0x8bd71987fffc51e9ull, final_hash 0x58b9e653d25a4647ull -> 0xaa98c069e5a019a7ull
//   GappedAdd/1/1: boundary 0x8429bf8f9c179793ull -> 0x7b93202bd79c1393ull, rows 0xa8491ce8abf7d3ffull -> 0xa4421baf09234dd7ull, final_hash 0x803cb88784ce9026ull -> 0xe086e35f4f128b46ull
//   GappedAdd/1/0: boundary 0x8429bf8f9c179793ull -> 0x7b93202bd79c1393ull, final_hash 0x803cb88784ce9026ull -> 0xe086e35f4f128b46ull
//   DeclinedReversal/0/1: boundary 0xd0083ac2e7a9723eull -> 0xfcb9145b39ec7b5aull, rows 0x8567c0614fd76d26ull -> 0xbbddf0514f17aef7ull, final_hash 0x8f1c4a1a41f5a3bcull -> 0x764450acb0596bfcull
//   DeclinedReversal/0/0: boundary 0xd0083ac2e7a9723eull -> 0xfcb9145b39ec7b5aull, final_hash 0x8f1c4a1a41f5a3bcull -> 0x764450acb0596bfcull
//   DeclinedReversal/1/1: boundary 0x0fd76da84e65f1c0ull -> 0x4a1378eba012ef40ull, rows 0x1eb7bc54208e0534ull -> 0x16ea86de895d5b40ull, final_hash 0x22d70277dc1fc0a4ull -> 0x14734f0e113371e4ull
//   DeclinedReversal/1/0: boundary 0x0fd76da84e65f1c0ull -> 0x4a1378eba012ef40ull, final_hash 0x22d70277dc1fc0a4ull -> 0x14734f0e113371e4ull
//   CalcOnFills/0/1: boundary 0xdd17a201bb4d06b2ull -> 0x7641907936993779ull, rows 0x52de59217319fd8aull -> 0x3777fe6ece242880ull, final_hash 0xfe5dc3ec475477d9ull -> 0x2583ce2bc6a3c1d9ull
//   CalcOnFills/0/0: boundary 0xdd17a201bb4d06b2ull -> 0x7641907936993779ull, final_hash 0xfe5dc3ec475477d9ull -> 0x2583ce2bc6a3c1d9ull
//   CalcOnFills/1/1: boundary 0xaa733db98dd5e688ull -> 0xd120e8fefb0dc236ull, rows 0x07c506ff68fc1a7bull -> 0xdbb28de374d30bc3ull, final_hash 0xcd17129763baf911ull -> 0xad6e26cf69199431ull
//   CalcOnFills/1/0: boundary 0xaa733db98dd5e688ull -> 0xd120e8fefb0dc236ull, final_hash 0xcd17129763baf911ull -> 0xad6e26cf69199431ull
//   CloseOrders/0/1: boundary 0x31b0c8d9e01f772full -> 0x78ff3352f7085436ull, rows 0x09c999edd76d4fdaull -> 0x896bcdcf15c8a4c6ull, final_hash 0x2d39ec28cc86f100ull -> 0x8e67de695bfb2c60ull
//   CloseOrders/0/0: boundary 0x31b0c8d9e01f772full -> 0x78ff3352f7085436ull, final_hash 0x2d39ec28cc86f100ull -> 0x8e67de695bfb2c60ull
//   CloseOrders/1/1: boundary 0xf65b916be995d95full -> 0xe00ae8be3caf3315ull, rows 0x755bccd5cafc099eull -> 0x2584350c36f68309ull, final_hash 0x6281f01aff005efeull -> 0xa998448999ff9b1eull
//   CloseOrders/1/0: boundary 0xf65b916be995d95full -> 0xe00ae8be3caf3315ull, final_hash 0x6281f01aff005efeull -> 0xa998448999ff9b1eull
//   CloseOrdersSlipped/0/1: boundary 0xf41f34b44f14ed1bull -> 0x58e9160429c03bcaull, rows 0x88cca9165f3f9ca5ull -> 0xd3632e32e35ef626ull, final_hash 0x184081a51dee14b6ull -> 0x13f82da0279b5836ull
//   CloseOrdersSlipped/0/0: boundary 0xf41f34b44f14ed1bull -> 0x58e9160429c03bcaull, final_hash 0x184081a51dee14b6ull -> 0x13f82da0279b5836ull
//   CloseOrdersSlipped/1/1: boundary 0xefc7d84261df23b7ull -> 0x3507072a3e435b83ull, rows 0x0952c5f9a055c769ull -> 0xc5d77a9b36fdec85ull, final_hash 0xdbb9a359df5b7ba7ull -> 0xc7b132391c547427ull
//   CloseOrdersSlipped/1/0: boundary 0xefc7d84261df23b7ull -> 0x3507072a3e435b83ull, final_hash 0xdbb9a359df5b7ba7ull -> 0xc7b132391c547427ull
//   IntradayLoss/0/1: boundary 0x45d88fb7f59423e4ull -> 0x644e48072a025ba8ull, rows 0xf597c17beff44c38ull -> 0x0421711a90fdf429ull, final_hash 0xb18331055f670401ull -> 0xecca5625486ab2e1ull
//   IntradayLoss/0/0: boundary 0x45d88fb7f59423e4ull -> 0x644e48072a025ba8ull, final_hash 0xb18331055f670401ull -> 0xecca5625486ab2e1ull
//   IntradayLoss/1/1: boundary 0xdccf9450e8e7c00cull -> 0xce3032bd544d7840ull, rows 0x488f8a32366e0cafull -> 0x4e9d2d333bd5f470ull, final_hash 0x08be7263bb9faf0eull -> 0x4e071c66b57dfeaeull
//   IntradayLoss/1/0: boundary 0xdccf9450e8e7c00cull -> 0xce3032bd544d7840ull, final_hash 0x08be7263bb9faf0eull -> 0x4e071c66b57dfeaeull
//   IntradayCapDeferred/0/1: boundary 0x477d0d155ce99044ull -> 0x93a814e5f6e8feb7ull, rows 0xd36b92908117e322ull -> 0xbbbb2712dbbd9ac8ull, final_hash 0xd7b1c15ee8d83724ull -> 0x77c142bb11eab624ull
//   IntradayCapDeferred/0/0: boundary 0x477d0d155ce99044ull -> 0x93a814e5f6e8feb7ull, final_hash 0xd7b1c15ee8d83724ull -> 0x77c142bb11eab624ull
//   IntradayCapDeferred/1/1: boundary 0x1b27e4ab14777901ull -> 0xe23e69831f88d404ull, rows 0xbc24b0cb7453804bull -> 0x63469b00b6747db8ull, final_hash 0x58271303a14cab9bull -> 0x72de8fef40c4c89bull
//   IntradayCapDeferred/1/0: boundary 0x1b27e4ab14777901ull -> 0xe23e69831f88d404ull, final_hash 0x58271303a14cab9bull -> 0x72de8fef40c4c89bull
//   PreopenSlice/0/1: boundary 0x85bac68b85fa1b10ull -> 0x9f401876dd941c1full, rows 0xba4b398db082d988ull -> 0xbbce87ebf0d3f638ull, final_hash 0xc4645f9196ec1c52ull -> 0xf73c6812e8dd0f92ull
//   PreopenSlice/0/0: boundary 0x85bac68b85fa1b10ull -> 0x9f401876dd941c1full, final_hash 0xc4645f9196ec1c52ull -> 0xf73c6812e8dd0f92ull
//   PreopenSlice/1/1: boundary 0x3c681ec4f8ea88e9ull -> 0x98345cf423b84f80ull, rows 0xcfdbbdabfcceb515ull -> 0x36db489e43fd8218ull, final_hash 0x43fed91080dfbea0ull -> 0xa5916c1cffd7bae0ull
//   PreopenSlice/1/0: boundary 0x3c681ec4f8ea88e9ull -> 0x98345cf423b84f80ull, final_hash 0x43fed91080dfbea0ull -> 0xa5916c1cffd7bae0ull
//   SameBarBatch/0/1: boundary 0xd8c6014359e3436dull -> 0xcfa0ce2dfed4b2e4ull, rows 0x56ce4bb7913dd63dull -> 0x7de7b618b505f51eull, final_hash 0x1e3f3c2b9879352full -> 0x0bb34499121582afull
//   SameBarBatch/0/0: boundary 0xd8c6014359e3436dull -> 0xcfa0ce2dfed4b2e4ull, final_hash 0x1e3f3c2b9879352full -> 0x0bb34499121582afull
//   SameBarBatch/1/1: boundary 0xb74c80da185d6f7cull -> 0x4557f9683348bf23ull, rows 0xd3659fc4f7228afcull -> 0x79d43d1295ddc801ull, final_hash 0xcc0463b3d75fe13cull -> 0x26a5e7a6d5104dbcull
//   SameBarBatch/1/0: boundary 0xb74c80da185d6f7cull -> 0x4557f9683348bf23ull, final_hash 0xcc0463b3d75fe13cull -> 0x26a5e7a6d5104dbcull
//   CommissionedShort/0/1: boundary 0xb3b9a9d400a706b7ull -> 0x18b476bd2a3db96dull, rows 0xe36126265b8bf576ull -> 0x54b6ba2e7a2e11c2ull, final_hash 0x23caa9e57f9f6fb8ull -> 0x48a9193b2c1c1118ull
//   CommissionedShort/0/0: boundary 0xb3b9a9d400a706b7ull -> 0x18b476bd2a3db96dull, final_hash 0x23caa9e57f9f6fb8ull -> 0x48a9193b2c1c1118ull
//   CommissionedShort/1/1: boundary 0x1fba48a99176b809ull -> 0xb24ff7e17f80c347ull, rows 0x8599d32cc4e3f365ull -> 0x20608b72a057ada4ull, final_hash 0xc1bb33f8955d526dull -> 0x3ef1eaec89e6430dull
//   CommissionedShort/1/0: boundary 0x1fba48a99176b809ull -> 0xb24ff7e17f80c347ull, final_hash 0xc1bb33f8955d526dull -> 0x3ef1eaec89e6430dull
//   AccountFx/0/1: boundary 0x7ea7cc0696e4e706ull -> 0xaeec7af5859fe6b3ull, rows 0x5d06a315cd828e3aull -> 0x37039a16e8c77a7bull, final_hash 0xf3a8b7577af41cbcull -> 0x2a28b4e61cd5cbbcull
//   AccountFx/0/0: boundary 0x7ea7cc0696e4e706ull -> 0xaeec7af5859fe6b3ull, final_hash 0xf3a8b7577af41cbcull -> 0x2a28b4e61cd5cbbcull
//   Stream/0/1: boundary 0xb558b6c7840b2228ull -> 0x49574a22705f52c0ull, rows 0x34ad20d2694b5c4eull -> 0x3cade1c0a6b65b75ull, final_hash 0xc9c5e2681a211fdaull -> 0x8c9bb935bf0c32daull
//   Stream/0/0: boundary 0xb558b6c7840b2228ull -> 0x49574a22705f52c0ull, final_hash 0xc9c5e2681a211fdaull -> 0x8c9bb935bf0c32daull
//   Random01/0/1: boundary 0x7b26a7a4fd8ca837ull -> 0xc538d8fca421c703ull, rows 0x8b38d2c0ee3ae09bull -> 0xc035295ef347b140ull, final_hash 0x266b3c97e2229932ull -> 0x166e28e2277135d2ull
//   Random01/0/0: boundary 0x7b26a7a4fd8ca837ull -> 0xc538d8fca421c703ull, final_hash 0x266b3c97e2229932ull -> 0x166e28e2277135d2ull
//   Random01/1/1: boundary 0x240a7d06f5858192ull -> 0x5b8b5e29d258d71cull, rows 0x5a4bde6c69234036ull -> 0x16a72508f5fdd125ull, final_hash 0xc2da049b01eede0eull -> 0xa0becd4ec596146eull
//   Random01/1/0: boundary 0x240a7d06f5858192ull -> 0x5b8b5e29d258d71cull, final_hash 0xc2da049b01eede0eull -> 0xa0becd4ec596146eull
//   Random02/0/1: boundary 0xf50e670c28558c70ull -> 0xf933c58464603966ull, rows 0xc237af8c6ea5d8a0ull -> 0x8549ba7d7e735482ull, final_hash 0x785608d44d074ae6ull -> 0xd9870babe5d18626ull
//   Random02/0/0: boundary 0xf50e670c28558c70ull -> 0xf933c58464603966ull, final_hash 0x785608d44d074ae6ull -> 0xd9870babe5d18626ull
//   Random02/1/1: boundary 0x32b5473f018894caull -> 0x25ba5f1040df3b56ull, rows 0xbbb6be89045a263dull -> 0x1593a8e96a0c90a9ull, final_hash 0x537ce6356efa7dcdull -> 0x0fb50af38c25c54dull
//   Random02/1/0: boundary 0x32b5473f018894caull -> 0x25ba5f1040df3b56ull, final_hash 0x537ce6356efa7dcdull -> 0x0fb50af38c25c54dull
//   Random03/0/1: boundary 0x4de9d3289f070b10ull -> 0xb5a3f885ba0143fdull, rows 0xc623f8fada361795ull -> 0xd91b7712cc62209bull, final_hash 0xbc66b161650e945aull -> 0xd93ef819aff693f3ull
//   Random03/0/0: boundary 0x4de9d3289f070b10ull -> 0xb5a3f885ba0143fdull, final_hash 0xbc66b161650e945aull -> 0xd93ef819aff693f3ull
//   Random03/1/1: boundary 0x74c92954e88611faull -> 0x36230659e7bf570eull, rows 0xff0a6422eb94899eull -> 0xdb83075a5690e996ull, final_hash 0x66e224895c00a770ull -> 0x23acbc0041308125ull
//   Random03/1/0: boundary 0x74c92954e88611faull -> 0x36230659e7bf570eull, final_hash 0x66e224895c00a770ull -> 0x23acbc0041308125ull
//   Random04/0/1: boundary 0xc803c2750b61157dull -> 0x0c41be29e4497a7cull, rows 0x32e6028cb8a54dc8ull -> 0x1fdaabb2a1c312cdull, final_hash 0x84461297f142b9efull -> 0x542f1b01ef32d535ull
//   Random04/0/0: boundary 0xc803c2750b61157dull -> 0x0c41be29e4497a7cull, final_hash 0x84461297f142b9efull -> 0x542f1b01ef32d535ull
//   Random04/1/1: boundary 0xaf56d9261eb50536ull -> 0x93ade030662e0b77ull, rows 0xfece30308981fb23ull -> 0x5beecc5dc910feb8ull, final_hash 0xcd21899a90f1d564ull -> 0x254f4f4933be69e0ull
//   Random04/1/0: boundary 0xaf56d9261eb50536ull -> 0x93ade030662e0b77ull, final_hash 0xcd21899a90f1d564ull -> 0x254f4f4933be69e0ull
//   Random05/0/1: boundary 0xc8efa2a84661d593ull -> 0x38db302327d01e80ull, rows 0x90b1a6e9fbe4e13full -> 0x2461425b8e878f0dull, final_hash 0x2dd0cf2ce3ea761eull -> 0xe32002fbd2d6ea3eull
//   Random05/0/0: boundary 0xc8efa2a84661d593ull -> 0x38db302327d01e80ull, final_hash 0x2dd0cf2ce3ea761eull -> 0xe32002fbd2d6ea3eull
//   Random05/1/1: boundary 0x18519fd8ab2ecf78ull -> 0xe3ae54dee0ba6db5ull, rows 0x967a69d448f6b43aull -> 0xc1c6474702bc75e0ull, final_hash 0x1733e9f06b55202cull -> 0x70343cf2d03a75ebull
//   Random05/1/0: boundary 0x18519fd8ab2ecf78ull -> 0xe3ae54dee0ba6db5ull, final_hash 0x1733e9f06b55202cull -> 0x70343cf2d03a75ebull
//   Random06/0/1: boundary 0x2bfc102809cb61b6ull -> 0xecb44da2cbdb5c42ull, rows 0xe71623e0f3912192ull -> 0x5485171eedfc86cfull, final_hash 0xbe2d610924b8c00dull -> 0xff2efe1925e45a9dull
//   Random06/0/0: boundary 0x2bfc102809cb61b6ull -> 0xecb44da2cbdb5c42ull, final_hash 0xbe2d610924b8c00dull -> 0xff2efe1925e45a9dull
//   Random06/1/1: boundary 0xe00ef146710c5f72ull -> 0x65cc03efd59ec6b5ull, rows 0xf468c8529e501c5full -> 0x2dce2153546130dbull, final_hash 0x814550b3d8ab202aull -> 0x1130940f86f108d2ull
//   Random06/1/0: boundary 0xe00ef146710c5f72ull -> 0x65cc03efd59ec6b5ull, final_hash 0x814550b3d8ab202aull -> 0x1130940f86f108d2ull
//   Random07/0/1: boundary 0x4a60ce0b1c4fb021ull -> 0x7bf47df91573ab9cull, rows 0xd3043f597a7a6f7eull -> 0x3c1feb47a4d6d81eull, final_hash 0xbfd9ebdfdd9a9abbull -> 0x438a828933e58c5bull
//   Random07/0/0: boundary 0x4a60ce0b1c4fb021ull -> 0x7bf47df91573ab9cull, final_hash 0xbfd9ebdfdd9a9abbull -> 0x438a828933e58c5bull
//   Random07/1/1: boundary 0x8f487efcaf6960daull -> 0x29fcc776be13bdf5ull, rows 0x9ddf86f7c192467bull -> 0x9a5ab1b2b00efff1ull, final_hash 0xb858f3c326ae5bebull -> 0x353c5f0e5bc1c22bull
//   Random07/1/0: boundary 0x8f487efcaf6960daull -> 0x29fcc776be13bdf5ull, final_hash 0xb858f3c326ae5bebull -> 0x353c5f0e5bc1c22bull
//   Random08/0/1: boundary 0xdf32ef61cd4e19eeull -> 0xc2f66d9e5f4943c7ull, rows 0xfd32cff83453f293ull -> 0xf4a38750150093e6ull, final_hash 0x23acd097ec38f43aull -> 0x9ce7eb6ee2b122baull
//   Random08/0/0: boundary 0xdf32ef61cd4e19eeull -> 0xc2f66d9e5f4943c7ull, final_hash 0x23acd097ec38f43aull -> 0x9ce7eb6ee2b122baull
//   Random08/1/1: boundary 0x869ee3e727ef0b05ull -> 0xbc7e1d017519ee12ull, rows 0x64f491f787b05affull -> 0xc18ef29ec0f4fa8eull, final_hash 0x11144c9c51cb89f3ull -> 0xbd83191789f76873ull
//   Random08/1/0: boundary 0x869ee3e727ef0b05ull -> 0xbc7e1d017519ee12ull, final_hash 0x11144c9c51cb89f3ull -> 0xbd83191789f76873ull
//   Random09/0/1: boundary 0xf123ed994915e172ull -> 0x400c46d70e6e84bcull, rows 0xe262ad1d42b22aa2ull -> 0xc58cc1d4b5bd3580ull, final_hash 0x24d07dfd4c311e09ull -> 0x1f6cdd2e111e016aull
//   Random09/0/0: boundary 0xf123ed994915e172ull -> 0x400c46d70e6e84bcull, final_hash 0x24d07dfd4c311e09ull -> 0x1f6cdd2e111e016aull
//   Random09/1/1: boundary 0x28f03f19f3977a71ull -> 0x32d4b35f029bad56ull, rows 0x29fa1939a71c5214ull -> 0x447742874dde46e0ull, final_hash 0xf22f979ee11a143full -> 0x3d99e7abdd92a773ull
//   Random09/1/0: boundary 0x28f03f19f3977a71ull -> 0x32d4b35f029bad56ull, final_hash 0xf22f979ee11a143full -> 0x3d99e7abdd92a773ull
//   Random10/0/1: boundary 0xb3861d80e682c693ull -> 0xe529db3277bf6dd9ull, rows 0xe5b5b2919d650a05ull -> 0x1a655455a6bd3b6full, final_hash 0x92408fc414e06780ull -> 0xffdc77023cb52b44ull
//   Random10/0/0: boundary 0xb3861d80e682c693ull -> 0xe529db3277bf6dd9ull, final_hash 0x92408fc414e06780ull -> 0xffdc77023cb52b44ull
//   Random10/1/1: boundary 0x69fe10c28684def0ull -> 0xb3a8db733c3f30bdull, rows 0x10dfb593a8ec827cull -> 0xa2424fa6550c3ef1ull, final_hash 0x6a8371ba10724f52ull -> 0x61b614a68f564bf0ull
//   Random10/1/0: boundary 0x69fe10c28684def0ull -> 0xb3a8db733c3f30bdull, final_hash 0x6a8371ba10724f52ull -> 0x61b614a68f564bf0ull
//   Random11/0/1: boundary 0x90100a03a86d0cdbull -> 0x805038d1cb0a3848ull, rows 0x016b0db6bef2264cull -> 0xebc3fde6db4a37f3ull, final_hash 0x185f0857180c5a28ull -> 0x27bc15c5c142c728ull
//   Random11/0/0: boundary 0x90100a03a86d0cdbull -> 0x805038d1cb0a3848ull, final_hash 0x185f0857180c5a28ull -> 0x27bc15c5c142c728ull
//   Random11/1/1: boundary 0x84170dd33baa79d9ull -> 0x4a739854a58a3db9ull, rows 0x1a59bcbe0a910135ull -> 0xc91f1e4519586a06ull, final_hash 0x41861834717a9917ull -> 0x8af717fd3fa04097ull
//   Random11/1/0: boundary 0x84170dd33baa79d9ull -> 0x4a739854a58a3db9ull, final_hash 0x41861834717a9917ull -> 0x8af717fd3fa04097ull
//   Random12/0/1: boundary 0x3d418ef44da4cd2eull -> 0xb9a9bb3fafab7349ull, rows 0xe892e674e3e6e0caull -> 0xe93fb7b821f6a7feull, final_hash 0x4e9bd726c9f377b7ull -> 0x29c94b5df165789aull
//   Random12/0/0: boundary 0x3d418ef44da4cd2eull -> 0xb9a9bb3fafab7349ull, final_hash 0x4e9bd726c9f377b7ull -> 0x29c94b5df165789aull
//   Random12/1/1: boundary 0x1fc620580d6c6a8cull -> 0x298ab491e3caa61full, rows 0xba2f51ae1c4ffcaeull -> 0xf8e78400f1c148acull, final_hash 0x5209c01b2d9075bbull -> 0x927c4394206b42b2ull
//   Random12/1/0: boundary 0x1fc620580d6c6a8cull -> 0x298ab491e3caa61full, final_hash 0x5209c01b2d9075bbull -> 0x927c4394206b42b2ull
//   Random13/0/1: boundary 0xc330ac11cbbddd41ull -> 0xf255fd63895e7badull, rows 0xe0a3d24e78674f95ull -> 0x41470781ab6bef64ull, final_hash 0xefab5484e3574594ull -> 0x57de0e46784b0f54ull
//   Random13/0/0: boundary 0xc330ac11cbbddd41ull -> 0xf255fd63895e7badull, final_hash 0xefab5484e3574594ull -> 0x57de0e46784b0f54ull
//   Random13/1/1: boundary 0xcdb3c6546824667dull -> 0x7abd074c56aca8c6ull, rows 0x653d5c4469730325ull -> 0x41de5734424c47edull, final_hash 0x027984836057c1fbull -> 0xa6590b3d3950e7bbull
//   Random13/1/0: boundary 0xcdb3c6546824667dull -> 0x7abd074c56aca8c6ull, final_hash 0x027984836057c1fbull -> 0xa6590b3d3950e7bbull
//   Random14/0/1: boundary 0x1bc30bb176abfe75ull -> 0x6b59b79be4590a72ull, rows 0x38ac385d83173e6dull -> 0x6d4cbed6a7d3b423ull, final_hash 0x240563decf410a07ull -> 0x918405ca8ede2f52ull
//   Random14/0/0: boundary 0x1bc30bb176abfe75ull -> 0x6b59b79be4590a72ull, final_hash 0x240563decf410a07ull -> 0x918405ca8ede2f52ull
//   Random14/1/1: boundary 0xf70698eaf69fe0f7ull -> 0x8dfaddf560dc80caull, rows 0x32373b160f2cb0a4ull -> 0x13e689009402d1e0ull, final_hash 0x2a207608d53d6e31ull -> 0x70415e0fc326b13cull
//   Random14/1/0: boundary 0xf70698eaf69fe0f7ull -> 0x8dfaddf560dc80caull, final_hash 0x2a207608d53d6e31ull -> 0x70415e0fc326b13cull
//   Random15/0/1: boundary 0x8d19883bfd7b9827ull -> 0x1fe125a3fb2912dfull, rows 0x617a8b521ffd19a8ull -> 0x9ef69d4200bfb809ull, final_hash 0xc5c912afdfb5429eull -> 0xf8da94854e79d89eull
//   Random15/0/0: boundary 0x8d19883bfd7b9827ull -> 0x1fe125a3fb2912dfull, final_hash 0xc5c912afdfb5429eull -> 0xf8da94854e79d89eull
//   Random15/1/1: boundary 0xce37c225571916fbull -> 0x7b17bf5a43044023ull, rows 0x5ea9fcc2c1385c3full -> 0xdeec1e0290d1370dull, final_hash 0xf1a244775b55839dull -> 0x01758143c50ac69dull
//   Random15/1/0: boundary 0xce37c225571916fbull -> 0x7b17bf5a43044023ull, final_hash 0xf1a244775b55839dull -> 0x01758143c50ac69dull
//   Random16/0/1: boundary 0x41c794238409bacbull -> 0xde7f3e61caa50135ull, rows 0xe3000785740c45c4ull -> 0x9593cb63a9a06f14ull, final_hash 0xdbb1c1b8835a2f52ull -> 0xc99a0f083d0b2507ull
//   Random16/0/0: boundary 0x41c794238409bacbull -> 0xde7f3e61caa50135ull, final_hash 0xdbb1c1b8835a2f52ull -> 0xc99a0f083d0b2507ull
//   Random16/1/1: boundary 0xb469144e85e0a627ull -> 0xffbc34c7947c611bull, rows 0x5adace02ce0745bcull -> 0xa2b9ee52a1338391ull, final_hash 0xd6a03051ba6c30efull -> 0x1f80513beefa0b1aull
//   Random16/1/0: boundary 0xb469144e85e0a627ull -> 0xffbc34c7947c611bull, final_hash 0xd6a03051ba6c30efull -> 0x1f80513beefa0b1aull
//   Random17/0/1: boundary 0x6304fa3c28e07e49ull -> 0x15bab2d913fb1d81ull, rows 0xf1ed3675ad25ec11ull -> 0x0a3d587bbe912dcfull, final_hash 0xfda9c1caff36448bull -> 0x7185bfaebb406df5ull
//   Random17/0/0: boundary 0x6304fa3c28e07e49ull -> 0x15bab2d913fb1d81ull, final_hash 0xfda9c1caff36448bull -> 0x7185bfaebb406df5ull
//   Random17/1/1: boundary 0x91c41f4b53c60db8ull -> 0xa978788efbcc1631ull, rows 0x4927f647a64a6aa1ull -> 0xbcbe24594a8acfcaull, final_hash 0xb386dd8b4f22a827ull -> 0x285eaf39ec559587ull
//   Random17/1/0: boundary 0x91c41f4b53c60db8ull -> 0xa978788efbcc1631ull, final_hash 0xb386dd8b4f22a827ull -> 0x285eaf39ec559587ull
//   Random18/0/1: boundary 0x2f90853903ca8075ull -> 0x90ed08a2949b1fb6ull, rows 0x9614b30d8372e1b6ull -> 0x665cda1c725bc1b2ull, final_hash 0x827427f9640b4e97ull -> 0xe16bbfbfa58dbeb1ull
//   Random18/0/0: boundary 0x2f90853903ca8075ull -> 0x90ed08a2949b1fb6ull, final_hash 0x827427f9640b4e97ull -> 0xe16bbfbfa58dbeb1ull
//   Random18/1/1: boundary 0xd759ce46e3583dd6ull -> 0xbf864c04890cf915ull, rows 0x4d62656618897636ull -> 0x807a82ee057fbb5dull, final_hash 0x35a46c04db974779ull -> 0x5c359872c6618dd3ull
//   Random18/1/0: boundary 0xd759ce46e3583dd6ull -> 0xbf864c04890cf915ull, final_hash 0x35a46c04db974779ull -> 0x5c359872c6618dd3ull
//   Random19/0/1: boundary 0x0829e86674bb90a3ull -> 0x3c5cc975f928b775ull, rows 0x0c808692940a05a0ull -> 0xea691a951590ece8ull, final_hash 0x26e403c4671fad9full -> 0x17d53da80c3a895full
//   Random19/0/0: boundary 0x0829e86674bb90a3ull -> 0x3c5cc975f928b775ull, final_hash 0x26e403c4671fad9full -> 0x17d53da80c3a895full
//   Random19/1/1: boundary 0x62aea0c1de6a6c13ull -> 0x92536ad17b9fbf26ull, rows 0xf4f4a620ee4a7ab5ull -> 0xabc10759f5e1ffa1ull, final_hash 0xb4aa06caa7722a48ull -> 0x168791086f51c368ull
//   Random19/1/0: boundary 0x62aea0c1de6a6c13ull -> 0x92536ad17b9fbf26ull, final_hash 0xb4aa06caa7722a48ull -> 0x168791086f51c368ull
//   Random20/0/1: boundary 0x8caa054b399b232aull -> 0x90b20d166e1357e0ull, rows 0x4fc0f37c9645d067ull -> 0x808745030887aa13ull, final_hash 0x9facee5fae21aa7cull -> 0x3968c24c22199036ull
//   Random20/0/0: boundary 0x8caa054b399b232aull -> 0x90b20d166e1357e0ull, final_hash 0x9facee5fae21aa7cull -> 0x3968c24c22199036ull
//   Random20/1/1: boundary 0x0bed3f4e6ae2ef8full -> 0xa82d4e53d2192a5full, rows 0xbc77d10bf614561dull -> 0x8e1411c055e37af3ull, final_hash 0x0d9fbc941287b1cfull -> 0x5c29f15f02417fcaull
//   Random20/1/0: boundary 0x0bed3f4e6ae2ef8full -> 0xa82d4e53d2192a5full, final_hash 0x0d9fbc941287b1cfull -> 0x5c29f15f02417fcaull
//   Random21/0/1: boundary 0x546f79d5d3874035ull -> 0xe1da26acd373548aull, rows 0x57db503858f2c920ull -> 0xad828c8396454565ull, final_hash 0x6a7c93c51185957aull -> 0xd6a6f90f609ca64aull
//   Random21/0/0: boundary 0x546f79d5d3874035ull -> 0xe1da26acd373548aull, final_hash 0x6a7c93c51185957aull -> 0xd6a6f90f609ca64aull
//   Random21/1/1: boundary 0x61ab9c4cf365da62ull -> 0x1b2388f0f789a7d1ull, rows 0x6034eb0b07bc00b6ull -> 0xc1ca64a0715ca8b4ull, final_hash 0x8a67a9fe7abd9c00ull -> 0x08da0b92c166b77cull
//   Random21/1/0: boundary 0x61ab9c4cf365da62ull -> 0x1b2388f0f789a7d1ull, final_hash 0x8a67a9fe7abd9c00ull -> 0x08da0b92c166b77cull
//   Random22/0/1: boundary 0x7264962e97a25a80ull -> 0xef05a2f01ca0c05cull, rows 0x744915b658d1f5d1ull -> 0xb151ebfe9a44ebebull, final_hash 0x1a6bcb392d46b371ull -> 0x1b1b4c42bccc2191ull
//   Random22/0/0: boundary 0x7264962e97a25a80ull -> 0xef05a2f01ca0c05cull, final_hash 0x1a6bcb392d46b371ull -> 0x1b1b4c42bccc2191ull
//   Random22/1/1: boundary 0x47d74c02fc2519e4ull -> 0x1624d3651edc9089ull, rows 0x7443f9b7143dacd2ull -> 0x2a2f5457686fdb7full, final_hash 0xa04d40cbbd623427ull -> 0xb361721c9b7f57e7ull
//   Random22/1/0: boundary 0x47d74c02fc2519e4ull -> 0x1624d3651edc9089ull, final_hash 0xa04d40cbbd623427ull -> 0xb361721c9b7f57e7ull
//   Random23/0/1: boundary 0xfa4d25cb6d9764cbull -> 0xc50cf90af093d6e9ull, rows 0xdea9813bde333195ull -> 0x629f1e11fd65d1cdull, final_hash 0x5058d81da9e2cf89ull -> 0x9f14134203a5c6e9ull
//   Random23/0/0: boundary 0xfa4d25cb6d9764cbull -> 0xc50cf90af093d6e9ull, final_hash 0x5058d81da9e2cf89ull -> 0x9f14134203a5c6e9ull
//   Random23/1/1: boundary 0xd2626d74d1ddbe27ull -> 0x61be7e60a493c3efull, rows 0x55431bc925b28038ull -> 0x7182d347041d20e2ull, final_hash 0x510aa1745bdba1c7ull -> 0xcac3f08a3f6d7067ull
//   Random23/1/0: boundary 0xd2626d74d1ddbe27ull -> 0x61be7e60a493c3efull, final_hash 0x510aa1745bdba1c7ull -> 0xcac3f08a3f6d7067ull
//   Random24/0/1: boundary 0x1972ae0bc903694dull -> 0xadbbd26ef9c19430ull, rows 0x2b240d2a365b8703ull -> 0x7cea484a04d1bc6dull, final_hash 0x82e72364e836634full -> 0x880c60f0ef5d5a7dull
//   Random24/0/0: boundary 0x1972ae0bc903694dull -> 0xadbbd26ef9c19430ull, final_hash 0x82e72364e836634full -> 0x880c60f0ef5d5a7dull
//   Random24/1/1: boundary 0x3df4ec3fe0efc36full -> 0x91d34f247834f4e9ull, rows 0x8ee35827bfb734d3ull -> 0xf9fa951efcc4b1caull, final_hash 0x521e8d8456c37b6dull -> 0xc06e2e1df8db5231ull
//   Random24/1/0: boundary 0x3df4ec3fe0efc36full -> 0x91d34f247834f4e9ull, final_hash 0x521e8d8456c37b6dull -> 0xc06e2e1df8db5231ull
//   Random25/0/1: boundary 0x5fde9097294eff95ull -> 0x873e291d0017c5dcull, rows 0xeb739137b8b09c27ull -> 0xd20a941e2361c0dfull, final_hash 0x74d22f0254d1d14aull -> 0x7573fe39c01fb659ull
//   Random25/0/0: boundary 0x5fde9097294eff95ull -> 0x873e291d0017c5dcull, final_hash 0x74d22f0254d1d14aull -> 0x7573fe39c01fb659ull
//   Random25/1/1: boundary 0x61de85290b80e276ull -> 0x9006cf963c9d2db4ull, rows 0x3e2dace4bb30d118ull -> 0x39a1e5e11f193964ull, final_hash 0xe27506e279646458ull -> 0xb372cc6219683abdull
//   Random25/1/0: boundary 0x61de85290b80e276ull -> 0x9006cf963c9d2db4ull, final_hash 0xe27506e279646458ull -> 0xb372cc6219683abdull
//   Random26/0/1: boundary 0xf3bbd59278bbf967ull -> 0x406a1ebe98ed8ee5ull, rows 0x1bc27907f389539aull -> 0xd559a888703734a3ull, final_hash 0x86792f22105fe886ull -> 0x758182130fa5a986ull
//   Random26/0/0: boundary 0xf3bbd59278bbf967ull -> 0x406a1ebe98ed8ee5ull, final_hash 0x86792f22105fe886ull -> 0x758182130fa5a986ull
//   Random26/1/1: boundary 0x14e61f95689ec8dfull -> 0x28ce140c5a29687dull, rows 0x2117af0b816b84ebull -> 0x3d8702945df8ba26ull, final_hash 0x32b7fe08ce5005d2ull -> 0xeeb06d8c2a0c4772ull
//   Random26/1/0: boundary 0x14e61f95689ec8dfull -> 0x28ce140c5a29687dull, final_hash 0x32b7fe08ce5005d2ull -> 0xeeb06d8c2a0c4772ull
//   Random27/0/1: boundary 0x053cfa54c61f3bd4ull -> 0x51e3ce5734d5737cull, rows 0x49d4da1649eefffbull -> 0x35105942d4fa267full, final_hash 0x2b62c8cc0129f74cull -> 0x030065ad81ba4087ull
//   Random27/0/0: boundary 0x053cfa54c61f3bd4ull -> 0x51e3ce5734d5737cull, final_hash 0x2b62c8cc0129f74cull -> 0x030065ad81ba4087ull
//   Random27/1/1: boundary 0x26f99a57bee85343ull -> 0x81fa7403c9f754c1ull, rows 0x4ff364a8de81f569ull -> 0x4f43080f0a6c1974ull, final_hash 0xd48238aab27e8f44ull -> 0x900de7e225926b9bull
//   Random27/1/0: boundary 0x26f99a57bee85343ull -> 0x81fa7403c9f754c1ull, final_hash 0xd48238aab27e8f44ull -> 0x900de7e225926b9bull
//   Random28/0/1: boundary 0x5afaa18295f32ff1ull -> 0xa0bb8c1925814fe3ull, rows 0xca9c90143f0b6a95ull -> 0x8e8763454e7d2dcaull, final_hash 0xe019b821239c3290ull -> 0xe51c2406011cd87dull
//   Random28/0/0: boundary 0x5afaa18295f32ff1ull -> 0xa0bb8c1925814fe3ull, final_hash 0xe019b821239c3290ull -> 0xe51c2406011cd87dull
//   Random28/1/1: boundary 0x6d2667eba32721eeull -> 0xdb2802eb6d8819c7ull, rows 0x3c23578f7764250aull -> 0x910e834a102ac932ull, final_hash 0xdb07854a60f415d7ull -> 0x7406a539e21e57ceull
//   Random28/1/0: boundary 0x6d2667eba32721eeull -> 0xdb2802eb6d8819c7ull, final_hash 0xdb07854a60f415d7ull -> 0x7406a539e21e57ceull
//   Random29/0/1: boundary 0xd1301252d9b58f96ull -> 0x2bbdb428b4a78935ull, rows 0xa789410c6a57a22aull -> 0x6c7b12c7d5aa45e4ull, final_hash 0x595deac764871057ull -> 0xfd3d2fb6be6132d7ull
//   Random29/0/0: boundary 0xd1301252d9b58f96ull -> 0x2bbdb428b4a78935ull, final_hash 0x595deac764871057ull -> 0xfd3d2fb6be6132d7ull
//   Random29/1/1: boundary 0x1a25b83f5e6fed46ull -> 0x2bc2551fd2128e20ull, rows 0x85c4d848e014bb3cull -> 0xb9728dfab890bfd1ull, final_hash 0x13fb019ad44bec5aull -> 0x082924a3760602daull
//   Random29/1/0: boundary 0x1a25b83f5e6fed46ull -> 0x2bc2551fd2128e20ull, final_hash 0x13fb019ad44bec5aull -> 0x082924a3760602daull
//   Random30/0/1: boundary 0xa9365ffd65e05a09ull -> 0x585a1a9f34476a29ull, rows 0xc88de1ce1dcfafe1ull -> 0x5d09652b7dc7603full, final_hash 0x134c921985714562ull -> 0x8e3b3ec00a1454a2ull
//   Random30/0/0: boundary 0xa9365ffd65e05a09ull -> 0x585a1a9f34476a29ull, final_hash 0x134c921985714562ull -> 0x8e3b3ec00a1454a2ull
//   Random30/1/1: boundary 0x1facc2c1cfd4c971ull -> 0x8de0587cbe97fc0aull, rows 0x941084ae8c1b103bull -> 0x2fc1ebe82b1783eeull, final_hash 0xf2973241ae3d2097ull -> 0x7ffde30dc93fc9d7ull
//   Random30/1/0: boundary 0x1facc2c1cfd4c971ull -> 0x8de0587cbe97fc0aull, final_hash 0xf2973241ae3d2097ull -> 0x7ffde30dc93fc9d7ull
//   Random31/0/1: boundary 0x8eaa06b36232a908ull -> 0x3b5f096d5bca7d49ull, rows 0xc98390a9e23599d3ull -> 0xd72b574c253a553dull, final_hash 0xb86249f3491f97b0ull -> 0x466ccec496cced70ull
//   Random31/0/0: boundary 0x8eaa06b36232a908ull -> 0x3b5f096d5bca7d49ull, final_hash 0xb86249f3491f97b0ull -> 0x466ccec496cced70ull
//   Random31/1/1: boundary 0xf90b0737ee4a025aull -> 0xc14041a700ffb6c1ull, rows 0x09ec11f94ae3f675ull -> 0xe3f3a394089513b1ull, final_hash 0xc7f3afe378a05865ull -> 0xc8e0343f71af4c85ull
//   Random31/1/0: boundary 0xf90b0737ee4a025aull -> 0xc14041a700ffb6c1ull, final_hash 0xc7f3afe378a05865ull -> 0xc8e0343f71af4c85ull
//   Random32/0/1: boundary 0x32da5eed595ee5b4ull -> 0x7bb420637675ac73ull, rows 0xec4a0ece9475e1d3ull -> 0x7a70d1e9f78179c9ull, final_hash 0x4b6c0af81cc429f5ull -> 0x0e03ccad16dc63fdull
//   Random32/0/0: boundary 0x32da5eed595ee5b4ull -> 0x7bb420637675ac73ull, final_hash 0x4b6c0af81cc429f5ull -> 0x0e03ccad16dc63fdull
//   Random32/1/1: boundary 0xe733831f206a336aull -> 0x8bd26473f6dc3b55ull, rows 0xb4483230298afef5ull -> 0xeb260eee22e520f0ull, final_hash 0xe6f2b4aa4d8611a1ull -> 0x597150e94c1a4012ull
//   Random32/1/0: boundary 0xe733831f206a336aull -> 0x8bd26473f6dc3b55ull, final_hash 0xe6f2b4aa4d8611a1ull -> 0x597150e94c1a4012ull
//   Random33/0/1: boundary 0x33bf503af7204823ull -> 0xbfcfebe96632bd39ull, rows 0x39a8de40423427d1ull -> 0x116bc2f57887ba4bull, final_hash 0xbe29a314289e811cull -> 0xf8a0e855a842d39cull
//   Random33/0/0: boundary 0x33bf503af7204823ull -> 0xbfcfebe96632bd39ull, final_hash 0xbe29a314289e811cull -> 0xf8a0e855a842d39cull
//   Random33/1/1: boundary 0x7f150e22e1c3c861ull -> 0xe17f0353f37c41f1ull, rows 0xda9af32172dac1a4ull -> 0x0ba98d74e8b769b7ull, final_hash 0x1122e3cca5beb09dull -> 0xb76d3ca699ea4ebdull
//   Random33/1/0: boundary 0x7f150e22e1c3c861ull -> 0xe17f0353f37c41f1ull, final_hash 0x1122e3cca5beb09dull -> 0xb76d3ca699ea4ebdull
//   Random34/0/1: boundary 0x9191daa7f287cff2ull -> 0xea1b68237d95805full, rows 0x1351d75d55b69237ull -> 0xb29d9ea005d9c282ull, final_hash 0x53efe9facdfed383ull -> 0xb03d41aea9c00c63ull
//   Random34/0/0: boundary 0x9191daa7f287cff2ull -> 0xea1b68237d95805full, final_hash 0x53efe9facdfed383ull -> 0xb03d41aea9c00c63ull
//   Random34/1/1: boundary 0xe3bd733dbb7dd142ull -> 0x4ecacf8ab2d85c47ull, rows 0xcc37232ed176c590ull -> 0x294fe821fef3729dull, final_hash 0x3c1c21ded8a43a85ull -> 0xe4e38b6ada294505ull
//   Random34/1/0: boundary 0xe3bd733dbb7dd142ull -> 0x4ecacf8ab2d85c47ull, final_hash 0x3c1c21ded8a43a85ull -> 0xe4e38b6ada294505ull
//   Random35/0/1: boundary 0xa1dad91ce6005cbbull -> 0xeb16fb1a6bc80c17ull, rows 0xac8c4802e8a8b254ull -> 0x7265444996669f20ull, final_hash 0xc8f7b4decfbdeed1ull -> 0xb971c6bc6d7ac182ull
//   Random35/0/0: boundary 0xa1dad91ce6005cbbull -> 0xeb16fb1a6bc80c17ull, final_hash 0xc8f7b4decfbdeed1ull -> 0xb971c6bc6d7ac182ull
//   Random35/1/1: boundary 0x6ce4272e31e5439eull -> 0x193ec2cb9a163900ull, rows 0xf840ac1e5c21e71full -> 0x9233c78214742aa3ull, final_hash 0x0020809913835e3dull -> 0xa9bdcf22e28567b2ull
//   Random35/1/0: boundary 0x6ce4272e31e5439eull -> 0x193ec2cb9a163900ull, final_hash 0x0020809913835e3dull -> 0xa9bdcf22e28567b2ull
//   Random36/0/1: boundary 0xb6ed02402286f1daull -> 0x3e3529f5adea5e8aull, rows 0xb93cb982740efaf2ull -> 0x16d9ee97193355f5ull, final_hash 0x99b1254e54e63283ull -> 0x32a2c44c6f794a8cull
//   Random36/0/0: boundary 0xb6ed02402286f1daull -> 0x3e3529f5adea5e8aull, final_hash 0x99b1254e54e63283ull -> 0x32a2c44c6f794a8cull
//   Random36/1/1: boundary 0xe4e7726a4db33f47ull -> 0x99c3ad89ead2d6e0ull, rows 0xbbc67cbeef5f3d57ull -> 0x144bd2f3c5b9c0f8ull, final_hash 0xaf91a8392845aa5aull -> 0xe6c283fd13b0660cull
//   Random36/1/0: boundary 0xe4e7726a4db33f47ull -> 0x99c3ad89ead2d6e0ull, final_hash 0xaf91a8392845aa5aull -> 0xe6c283fd13b0660cull
//   Random37/0/1: boundary 0xf50f40fe8bb210c2ull -> 0x3a89ff92c403a3e7ull, rows 0x6830953a611d9b95ull -> 0xddda8d77310d918full, final_hash 0x218cf254fd19cf8aull -> 0xff9c74898bf3a72aull
//   Random37/0/0: boundary 0xf50f40fe8bb210c2ull -> 0x3a89ff92c403a3e7ull, final_hash 0x218cf254fd19cf8aull -> 0xff9c74898bf3a72aull
//   Random37/1/1: boundary 0x44783e84e44eaf3bull -> 0x8a36a09ee42999ecull, rows 0x5024d58d139a41c8ull -> 0xf12dd4800e96f492ull, final_hash 0x7d6333767228433aull -> 0x9f14bee9808ee8baull
//   Random37/1/0: boundary 0x44783e84e44eaf3bull -> 0x8a36a09ee42999ecull, final_hash 0x7d6333767228433aull -> 0x9f14bee9808ee8baull
//   Random38/0/1: boundary 0x9b34eab31c08b2e9ull -> 0x36ed3eee0da888c2ull, rows 0x611d2e69cd985562ull -> 0x2bf58dbe1c5bd9acull, final_hash 0xf756c93d8d25c11cull -> 0x5b82e26291364fc0ull
//   Random38/0/0: boundary 0x9b34eab31c08b2e9ull -> 0x36ed3eee0da888c2ull, final_hash 0xf756c93d8d25c11cull -> 0x5b82e26291364fc0ull
//   Random38/1/1: boundary 0x6b22f5a3ffc931ceull -> 0xa3225feaf19b98feull, rows 0xa60b5a9b3c472885ull -> 0x59c34402fcf68e2aull, final_hash 0xf2c798a5bba88d39ull -> 0x135197c1ef34cbbdull
//   Random38/1/0: boundary 0x6b22f5a3ffc931ceull -> 0xa3225feaf19b98feull, final_hash 0xf2c798a5bba88d39ull -> 0x135197c1ef34cbbdull
//   Random39/0/1: boundary 0x271e3d6676599351ull -> 0x9bcdaebb98702055ull, rows 0xd43319fbe54e5588ull -> 0xf4194fbb3f8e63f4ull, final_hash 0xbbf808ba5ac7b67eull -> 0x3026f01eb73dfcdaull
//   Random39/0/0: boundary 0x271e3d6676599351ull -> 0x9bcdaebb98702055ull, final_hash 0xbbf808ba5ac7b67eull -> 0x3026f01eb73dfcdaull
//   Random39/1/1: boundary 0x4b1fcedefee60801ull -> 0x5fa98522adc27aafull, rows 0xd3eb60fe967c52eeull -> 0x50b22f98ba965993ull, final_hash 0x6842fdc2e3fbde5dull -> 0x123f0c5b09aeae91ull
//   Random39/1/0: boundary 0x4b1fcedefee60801ull -> 0x5fa98522adc27aafull, final_hash 0x6842fdc2e3fbde5dull -> 0x123f0c5b09aeae91ull
//   Random40/0/1: boundary 0x246be525b446fce2ull -> 0x9f1a94ed263d51dfull, rows 0x9d244e811d5ca386ull -> 0x6f59acfa20c1f416ull, final_hash 0x933f71890476b2bbull -> 0x95af814f9835cb65ull
//   Random40/0/0: boundary 0x246be525b446fce2ull -> 0x9f1a94ed263d51dfull, final_hash 0x933f71890476b2bbull -> 0x95af814f9835cb65ull
//   Random40/1/1: boundary 0x04841e1d0f981de5ull -> 0xf0451d9a693e54e3ull, rows 0xc3ce4c5ae0eef6cdull -> 0x01721733b1316376ull, final_hash 0x41541580ac45b572ull -> 0x8fdb15e706d2b994ull
//   Random40/1/0: boundary 0x04841e1d0f981de5ull -> 0xf0451d9a693e54e3ull, final_hash 0x41541580ac45b572ull -> 0x8fdb15e706d2b994ull
//   Random41/0/1: boundary 0x01aece7db4fb0866ull -> 0x6509ace183e7d2cdull, rows 0x1b30dc30f66b89bcull -> 0x957c5244d07600b9ull, final_hash 0x691121b701b14a94ull -> 0xcc1203a69591b134ull
//   Random41/0/0: boundary 0x01aece7db4fb0866ull -> 0x6509ace183e7d2cdull, final_hash 0x691121b701b14a94ull -> 0xcc1203a69591b134ull
//   Random41/1/1: boundary 0x6a009217c0648447ull -> 0xd2d43ab5fdd2ef0bull, rows 0x94eeabc325d68785ull -> 0xb907bbe1bb2da083ull, final_hash 0x29d310f0bf1d7a89ull -> 0xc55d2d003a5bec69ull
//   Random41/1/0: boundary 0x6a009217c0648447ull -> 0xd2d43ab5fdd2ef0bull, final_hash 0x29d310f0bf1d7a89ull -> 0xc55d2d003a5bec69ull
//   Random42/0/1: boundary 0x983f3224390b3aa8ull -> 0xa0ee848263988a3dull, rows 0xdd47cc8bbcfac978ull -> 0x1f2ad0a937e24f39ull, final_hash 0xd5c7b24ea3676694ull -> 0xb124b9f52e8cf9f2ull
//   Random42/0/0: boundary 0x983f3224390b3aa8ull -> 0xa0ee848263988a3dull, final_hash 0xd5c7b24ea3676694ull -> 0xb124b9f52e8cf9f2ull
//   Random42/1/1: boundary 0x5391d71c90732f54ull -> 0x7f6282e75cc72bb0ull, rows 0x95d22736dbced96dull -> 0x23bb6075acaedb2eull, final_hash 0xa3fed64ce5a4b1f9ull -> 0xdb2120d5edab4d9full
//   Random42/1/0: boundary 0x5391d71c90732f54ull -> 0x7f6282e75cc72bb0ull, final_hash 0xa3fed64ce5a4b1f9ull -> 0xdb2120d5edab4d9full
//   Random43/0/1: boundary 0x3721d2c0c27485e6ull -> 0x83e2926a6d6dec9cull, rows 0x83e3892349cf9593ull -> 0x784d62a813c85f48ull, final_hash 0xeb9aef460c2a6b69ull -> 0x5d4d3ed83aa4608cull
//   Random43/0/0: boundary 0x3721d2c0c27485e6ull -> 0x83e2926a6d6dec9cull, final_hash 0xeb9aef460c2a6b69ull -> 0x5d4d3ed83aa4608cull
//   Random43/1/1: boundary 0x38e80c0ff09bd6efull -> 0xb9a953e47994593full, rows 0xb48d33783f27e610ull -> 0x879899b5598309eeull, final_hash 0x0584f3141a2ac711ull -> 0xb6e20a498ce1b25aull
//   Random43/1/0: boundary 0x38e80c0ff09bd6efull -> 0xb9a953e47994593full, final_hash 0x0584f3141a2ac711ull -> 0xb6e20a498ce1b25aull
//   Random44/0/1: boundary 0x40302399ca38ec05ull -> 0xdae57d80c4d2a634ull, rows 0x4bdc4b7a1c4ca040ull -> 0xf7669a1535370da9ull, final_hash 0x55eec4db28687678ull -> 0xc555f0e88b5eb378ull
//   Random44/0/0: boundary 0x40302399ca38ec05ull -> 0xdae57d80c4d2a634ull, final_hash 0x55eec4db28687678ull -> 0xc555f0e88b5eb378ull
//   Random44/1/1: boundary 0xb8a256af96ab69efull -> 0x360b704190f157adull, rows 0xf56d5278e6ece7caull -> 0x5b2a75cdabd7235cull, final_hash 0x49bc82761efd9785ull -> 0xde36f7f290af13a5ull
//   Random44/1/0: boundary 0xb8a256af96ab69efull -> 0x360b704190f157adull, final_hash 0x49bc82761efd9785ull -> 0xde36f7f290af13a5ull
//   Random45/0/1: boundary 0x2c707948f442e0a5ull -> 0xbf351c50f4a44f8full, rows 0xe0be91403cc03881ull -> 0xfee900af4573bbc1ull, final_hash 0x49b18e779e62a8fbull -> 0x7f2867c87c78723eull
//   Random45/0/0: boundary 0x2c707948f442e0a5ull -> 0xbf351c50f4a44f8full, final_hash 0x49b18e779e62a8fbull -> 0x7f2867c87c78723eull
//   Random45/1/1: boundary 0x8c2ae0a418e236daull -> 0x81ba9360ff25c670ull, rows 0xe32f963f031175d8ull -> 0xe345a7e76585b1deull, final_hash 0x6fe2fe4de0b41257ull -> 0x6c13a376f0a1a840ull
//   Random45/1/0: boundary 0x8c2ae0a418e236daull -> 0x81ba9360ff25c670ull, final_hash 0x6fe2fe4de0b41257ull -> 0x6c13a376f0a1a840ull
//   Random46/0/1: boundary 0xf293162843324a42ull -> 0x3ad713968f2546d9ull, rows 0x2fe9f58c05bd5391ull -> 0x84dd0930114cd829ull, final_hash 0x138273f0186f99a8ull -> 0x6bb382cfb976e148ull
//   Random46/0/0: boundary 0xf293162843324a42ull -> 0x3ad713968f2546d9ull, final_hash 0x138273f0186f99a8ull -> 0x6bb382cfb976e148ull
//   Random46/1/1: boundary 0x5c518c7c16ad6eb9ull -> 0x997f2e0ee9786d91ull, rows 0x7114f97576e05de1ull -> 0x1ce86cd2c755bea3ull, final_hash 0x02c866a863d14e29ull -> 0x556134f8585397c9ull
//   Random46/1/0: boundary 0x5c518c7c16ad6eb9ull -> 0x997f2e0ee9786d91ull, final_hash 0x02c866a863d14e29ull -> 0x556134f8585397c9ull
//   Random47/0/1: boundary 0xeb703ef1728b8316ull -> 0x8ce025f147bbdb2dull, rows 0xcf65482f5b03def1ull -> 0x74895c0d69d6b4a8ull, final_hash 0x6d733b355b0b4883ull -> 0x31ec37588708d5f1ull
//   Random47/0/0: boundary 0xeb703ef1728b8316ull -> 0x8ce025f147bbdb2dull, final_hash 0x6d733b355b0b4883ull -> 0x31ec37588708d5f1ull
//   Random47/1/1: boundary 0x25be4848720c17deull -> 0xebf0544eb982483aull, rows 0xb3c87f095d3d086dull -> 0xca410d7365dca790ull, final_hash 0xc9b10c1db4c2a51aull -> 0xa8aff582382caf48ull
//   Random47/1/0: boundary 0x25be4848720c17deull -> 0xebf0544eb982483aull, final_hash 0xc9b10c1db4c2a51aull -> 0xa8aff582382caf48ull
//   Random48/0/1: boundary 0xd0c92fe6fc290e0bull -> 0xaa6b18e4254e2f68ull, rows 0x0af2126a53f8f7b9ull -> 0x2f80186c69547a10ull, final_hash 0x840184ac798a5de2ull -> 0xaff43b38e6bc02acull
//   Random48/0/0: boundary 0xd0c92fe6fc290e0bull -> 0xaa6b18e4254e2f68ull, final_hash 0x840184ac798a5de2ull -> 0xaff43b38e6bc02acull
//   Random48/1/1: boundary 0xd39f4122a0d0a91dull -> 0x655a5637ae415d60ull, rows 0xd439da8c48c337ddull -> 0x13866e45be14eaeeull, final_hash 0x1969d9a52bdd51c2ull -> 0xa0e205aa768a0bc9ull
//   Random48/1/0: boundary 0xd39f4122a0d0a91dull -> 0x655a5637ae415d60ull, final_hash 0x1969d9a52bdd51c2ull -> 0xa0e205aa768a0bc9ull
// Pending-entry order handling re-harvested it the same way on its tree (62 of 272 runs move;
// see the lane's hash commit for why each moves):
//   Trail/0/1: boundary 0x5211ba6f22808f15 -> 0xa09d959161ab83b5, rows 0x5fd4f2baecf12c67 -> 0x6db293f4d9ba407e, final_hash 0x1ca55654b8ff3a6e -> 0xf9e526fb6a079950
//   Trail/0/0: boundary 0x5211ba6f22808f15 -> 0xa09d959161ab83b5, final_hash 0x1ca55654b8ff3a6e -> 0xf9e526fb6a079950
//   Trail/1/1: boundary 0x596611dc371ff159 -> 0x2a39cc8c834a5287, rows 0x5ebc78f3f36b3da8 -> 0xe23d175bdbe6d254, final_hash 0x2d3ea22c1cd861e4 -> 0xffac0df8a2dbc19e
//   Trail/1/0: boundary 0x596611dc371ff159 -> 0x2a39cc8c834a5287, final_hash 0x2d3ea22c1cd861e4 -> 0xffac0df8a2dbc19e
//   Random01/0/1: boundary 0xc538d8fca421c703 -> 0xfa3864e9f5f3a619, rows 0xc035295ef347b140 -> 0x22da84303f34b121, trades 0x5f25a36c2031c262 -> 0x71cab0c731b4168d, final_hash 0x166e28e2277135d2 -> 0xa142013345fb25dd
//   Random01/0/0: boundary 0xc538d8fca421c703 -> 0xfa3864e9f5f3a619, trades 0x5f25a36c2031c262 -> 0x71cab0c731b4168d, final_hash 0x166e28e2277135d2 -> 0xa142013345fb25dd
//   Random01/1/1: boundary 0x5b8b5e29d258d71c -> 0xfdafd368c22a3bb4, rows 0x16a72508f5fdd125 -> 0x30ace005c5ea2e1b, trades 0x81d6c3334c3a4ed0 -> 0xee55d992ca5fbe97, final_hash 0xa0becd4ec596146e -> 0xb44a05ed46f5109d
//   Random01/1/0: boundary 0x5b8b5e29d258d71c -> 0xfdafd368c22a3bb4, trades 0x81d6c3334c3a4ed0 -> 0xee55d992ca5fbe97, final_hash 0xa0becd4ec596146e -> 0xb44a05ed46f5109d
//   Random05/0/1: boundary 0x38db302327d01e80 -> 0x3e8e6495fe2e6dc1, rows 0x2461425b8e878f0d -> 0x2703dbc59d3516a6, trades 0xae3b2415c28fc5cb -> 0x5da77f8971db3d7a, final_hash 0xe32002fbd2d6ea3e -> 0xb72557b7f6894eaf
//   Random05/0/0: boundary 0x38db302327d01e80 -> 0x3e8e6495fe2e6dc1, trades 0xae3b2415c28fc5cb -> 0x5da77f8971db3d7a, final_hash 0xe32002fbd2d6ea3e -> 0xb72557b7f6894eaf
//   Random05/1/1: boundary 0xe3ae54dee0ba6db5 -> 0x4be132773d14c0e0, rows 0xc1c6474702bc75e0 -> 0xa6803dead66d3343, trades 0x6b60d1d77a27186f -> 0xdf770d465571b020, final_hash 0x70343cf2d03a75eb -> 0xb3561169b361d8bf
//   Random05/1/0: boundary 0xe3ae54dee0ba6db5 -> 0x4be132773d14c0e0, trades 0x6b60d1d77a27186f -> 0xdf770d465571b020, final_hash 0x70343cf2d03a75eb -> 0xb3561169b361d8bf
//   Random10/0/1: boundary 0xe529db3277bf6dd9 -> 0x998ee74ea73334c6, rows 0x1a655455a6bd3b6f -> 0x5a3104007433abc0, trades 0x70ed423d22403976 -> 0x274b98362186a62f, final_hash 0xffdc77023cb52b44 -> 0x0a7888fb9b890fb4, boundary_count 71 -> 70, trade_count 24 -> 23
//   Random10/0/0: boundary 0xe529db3277bf6dd9 -> 0x998ee74ea73334c6, trades 0x70ed423d22403976 -> 0x274b98362186a62f, final_hash 0xffdc77023cb52b44 -> 0x0a7888fb9b890fb4, boundary_count 71 -> 70, trade_count 24 -> 23
//   Random10/1/1: boundary 0xb3a8db733c3f30bd -> 0xde7dbd52ac33a7ff, rows 0xa2424fa6550c3ef1 -> 0xaf8f0ca763b06949, trades 0x2d930b1932bc89bd -> 0x5dcb9b87576b70ed, final_hash 0x61b614a68f564bf0 -> 0xfbe70c357ac296cf, boundary_count 68 -> 67, trade_count 23 -> 22
//   Random10/1/0: boundary 0xb3a8db733c3f30bd -> 0xde7dbd52ac33a7ff, trades 0x2d930b1932bc89bd -> 0x5dcb9b87576b70ed, final_hash 0x61b614a68f564bf0 -> 0xfbe70c357ac296cf, boundary_count 68 -> 67, trade_count 23 -> 22
//   Random13/0/1: boundary 0xf255fd63895e7bad -> 0x39caae56088c1db8, rows 0x41470781ab6bef64 -> 0x4028b545fb2c3ad9, trades 0xb5e34ee7b3268a86 -> 0x7f720ad1034d2991, final_hash 0x57de0e46784b0f54 -> 0xc19e5f5bbefe0e7f
//   Random13/0/0: boundary 0xf255fd63895e7bad -> 0x39caae56088c1db8, trades 0xb5e34ee7b3268a86 -> 0x7f720ad1034d2991, final_hash 0x57de0e46784b0f54 -> 0xc19e5f5bbefe0e7f
//   Random13/1/1: boundary 0x7abd074c56aca8c6 -> 0x07b714c492b5ae85, rows 0x41de5734424c47ed -> 0xa03b3f8bed95186d, trades 0xab774513033e4b33 -> 0xfe702e1eb2f469c0, final_hash 0xa6590b3d3950e7bb -> 0xa9f1d1a463925b52
//   Random13/1/0: boundary 0x7abd074c56aca8c6 -> 0x07b714c492b5ae85, trades 0xab774513033e4b33 -> 0xfe702e1eb2f469c0, final_hash 0xa6590b3d3950e7bb -> 0xa9f1d1a463925b52
//   Random14/0/1: boundary 0x6b59b79be4590a72 -> 0x21085d70db4c336b, rows 0x6d4cbed6a7d3b423 -> 0x394ebfbc2c15522a, trades 0xbcda0382be163781 -> 0x4e8d14373274d558, final_hash 0x918405ca8ede2f52 -> 0xad1f71b1afdd37f8, trade_count 17 -> 16
//   Random14/0/0: boundary 0x6b59b79be4590a72 -> 0x21085d70db4c336b, trades 0xbcda0382be163781 -> 0x4e8d14373274d558, final_hash 0x918405ca8ede2f52 -> 0xad1f71b1afdd37f8, trade_count 17 -> 16
//   Random14/1/1: boundary 0x8dfaddf560dc80ca -> 0x5a8dbff598244e8c, rows 0x13e689009402d1e0 -> 0x4c48857b5cd25816, trades 0x8bca41c28a85c67a -> 0xbec287230f684e1d, final_hash 0x70415e0fc326b13c -> 0x7f45221fb1111aa3, trade_count 17 -> 16
//   Random14/1/0: boundary 0x8dfaddf560dc80ca -> 0x5a8dbff598244e8c, trades 0x8bca41c28a85c67a -> 0xbec287230f684e1d, final_hash 0x70415e0fc326b13c -> 0x7f45221fb1111aa3, trade_count 17 -> 16
//   Random21/0/1: boundary 0xe1da26acd373548a -> 0x18e96beb584671fc, rows 0xad828c8396454565 -> 0x6c5b4e5a67209f94, trades 0x7d29f9137d1bc337 -> 0x0571605cf9e50eb1, final_hash 0xd6a6f90f609ca64a -> 0xca719be0f46f42ac
//   Random21/0/0: boundary 0xe1da26acd373548a -> 0x18e96beb584671fc, trades 0x7d29f9137d1bc337 -> 0x0571605cf9e50eb1, final_hash 0xd6a6f90f609ca64a -> 0xca719be0f46f42ac
//   Random21/1/1: boundary 0x1b2388f0f789a7d1 -> 0xd32a038cc5b6ea6e, rows 0xc1ca64a0715ca8b4 -> 0x9074957bf890f8e6, trades 0x32f61d041209dc84 -> 0x20e23c0060589e5e, final_hash 0x08da0b92c166b77c -> 0xb6387745e72b0075
//   Random21/1/0: boundary 0x1b2388f0f789a7d1 -> 0xd32a038cc5b6ea6e, trades 0x32f61d041209dc84 -> 0x20e23c0060589e5e, final_hash 0x08da0b92c166b77c -> 0xb6387745e72b0075
//   Random25/0/1: boundary 0x873e291d0017c5dc -> 0x1091baf336b7e96a, rows 0xd20a941e2361c0df -> 0x5836120ce0f3d783, trades 0x5ff4203ec9ac379e -> 0xf92cddf4fc024c49, final_hash 0x7573fe39c01fb659 -> 0x3f0d68bfc74cf35f
//   Random25/0/0: boundary 0x873e291d0017c5dc -> 0x1091baf336b7e96a, trades 0x5ff4203ec9ac379e -> 0xf92cddf4fc024c49, final_hash 0x7573fe39c01fb659 -> 0x3f0d68bfc74cf35f
//   Random25/1/1: boundary 0x9006cf963c9d2db4 -> 0x4c59eab8929878ab, rows 0x39a1e5e11f193964 -> 0x90bf03c0ed26cd99, trades 0x5ff4203ec9ac379e -> 0xf92cddf4fc024c49, final_hash 0xb372cc6219683abd -> 0xeb9d9c36364972df
//   Random25/1/0: boundary 0x9006cf963c9d2db4 -> 0x4c59eab8929878ab, trades 0x5ff4203ec9ac379e -> 0xf92cddf4fc024c49, final_hash 0xb372cc6219683abd -> 0xeb9d9c36364972df
//   Random26/0/1: rows 0xd559a888703734a3 -> 0xc4ceaa2f46b3b1c7, final_hash 0x758182130fa5a986 -> 0x6d9f1512cb3c63ef
//   Random26/0/0: final_hash 0x758182130fa5a986 -> 0x6d9f1512cb3c63ef
//   Random26/1/1: rows 0x3d8702945df8ba26 -> 0x383f34833e879b1b, final_hash 0xeeb06d8c2a0c4772 -> 0x500ef2279c277ba0
//   Random26/1/0: final_hash 0xeeb06d8c2a0c4772 -> 0x500ef2279c277ba0
//   Random27/0/1: boundary 0x51e3ce5734d5737c -> 0xeafcaf72c5794d88, rows 0x35105942d4fa267f -> 0xfbb77c6f11f0944f, final_hash 0x030065ad81ba4087 -> 0xf2d844781c8e9819
//   Random27/0/0: boundary 0x51e3ce5734d5737c -> 0xeafcaf72c5794d88, final_hash 0x030065ad81ba4087 -> 0xf2d844781c8e9819
//   Random27/1/1: boundary 0x81fa7403c9f754c1 -> 0x433fe5d0340138d8, rows 0x4f43080f0a6c1974 -> 0x80e409be19d6131d, final_hash 0x900de7e225926b9b -> 0x2a459b69d95400b1
//   Random27/1/0: boundary 0x81fa7403c9f754c1 -> 0x433fe5d0340138d8, final_hash 0x900de7e225926b9b -> 0x2a459b69d95400b1
//   Random31/0/1: boundary 0x3b5f096d5bca7d49 -> 0x09b545a0067e8c26, rows 0xd72b574c253a553d -> 0x3c6ae0150bb63629, final_hash 0x466ccec496cced70 -> 0xfaf6a143c8b0d038
//   Random31/0/0: boundary 0x3b5f096d5bca7d49 -> 0x09b545a0067e8c26, final_hash 0x466ccec496cced70 -> 0xfaf6a143c8b0d038
//   Random31/1/1: boundary 0xc14041a700ffb6c1 -> 0xb42bd9cfbe060a73, rows 0xe3f3a394089513b1 -> 0x928f7cfde5bdb105, final_hash 0xc8e0343f71af4c85 -> 0xf602f077ecb2b7cf
//   Random31/1/0: boundary 0xc14041a700ffb6c1 -> 0xb42bd9cfbe060a73, final_hash 0xc8e0343f71af4c85 -> 0xf602f077ecb2b7cf
//   Random32/0/1: boundary 0x7bb420637675ac73 -> 0x220cd02053dbc40a, rows 0x7a70d1e9f78179c9 -> 0x9afe2ada13350695, final_hash 0x0e03ccad16dc63fd -> 0xe577534dd3033b52
//   Random32/0/0: boundary 0x7bb420637675ac73 -> 0x220cd02053dbc40a, final_hash 0x0e03ccad16dc63fd -> 0xe577534dd3033b52
//   Random32/1/1: boundary 0x8bd26473f6dc3b55 -> 0xc0ca43094334f008, rows 0xeb260eee22e520f0 -> 0xe85eb4136b8c435d, final_hash 0x597150e94c1a4012 -> 0xba233c9fc46444a4
//   Random32/1/0: boundary 0x8bd26473f6dc3b55 -> 0xc0ca43094334f008, final_hash 0x597150e94c1a4012 -> 0xba233c9fc46444a4
//   Random36/0/1: boundary 0x3e3529f5adea5e8a -> 0xd4b5588948d4b755, rows 0x16d9ee97193355f5 -> 0x6af2dc7dd208ef5d, trades 0x8ee686191c3d0539 -> 0x24bf064fe8416ffd, final_hash 0x32a2c44c6f794a8c -> 0x1980e25b047dea78
//   Random36/0/0: boundary 0x3e3529f5adea5e8a -> 0xd4b5588948d4b755, trades 0x8ee686191c3d0539 -> 0x24bf064fe8416ffd, final_hash 0x32a2c44c6f794a8c -> 0x1980e25b047dea78
//   Random36/1/1: boundary 0x99c3ad89ead2d6e0 -> 0xd1532dd9d52ae5f4, rows 0x144bd2f3c5b9c0f8 -> 0x0e1d68d8d6c4c5e2, trades 0x10b01a5c8873f5d5 -> 0x86d1b68c9a0453a2, final_hash 0xe6c283fd13b0660c -> 0xe93d9e6c724efef6
//   Random36/1/0: boundary 0x99c3ad89ead2d6e0 -> 0xd1532dd9d52ae5f4, trades 0x10b01a5c8873f5d5 -> 0x86d1b68c9a0453a2, final_hash 0xe6c283fd13b0660c -> 0xe93d9e6c724efef6
//   Random40/0/1: boundary 0x9f1a94ed263d51df -> 0x869959795f89f7af, rows 0x6f59acfa20c1f416 -> 0xe9919376f3542ea7, final_hash 0x95af814f9835cb65 -> 0xd91533e6639e22f9
//   Random40/0/0: boundary 0x9f1a94ed263d51df -> 0x869959795f89f7af, final_hash 0x95af814f9835cb65 -> 0xd91533e6639e22f9
//   Random40/1/1: boundary 0xf0451d9a693e54e3 -> 0xf47407130500a9bd, rows 0x01721733b1316376 -> 0xda9b4928c023ca07, final_hash 0x8fdb15e706d2b994 -> 0x5a8f1ec5a18f3731
//   Random40/1/0: boundary 0xf0451d9a693e54e3 -> 0xf47407130500a9bd, final_hash 0x8fdb15e706d2b994 -> 0x5a8f1ec5a18f3731
//   Random43/0/1: boundary 0x83e2926a6d6dec9c -> 0x7fb8967d6d6d24d2, rows 0x784d62a813c85f48 -> 0x98cae92178fe91eb, final_hash 0x5d4d3ed83aa4608c -> 0xdc29a310e9c7d06b
//   Random43/0/0: boundary 0x83e2926a6d6dec9c -> 0x7fb8967d6d6d24d2, final_hash 0x5d4d3ed83aa4608c -> 0xdc29a310e9c7d06b
//   Random43/1/1: boundary 0xb9a953e47994593f -> 0xffd1c55ce888ef72, rows 0x879899b5598309ee -> 0x8ac3c2c1053a4819, final_hash 0xb6e20a498ce1b25a -> 0x45393018e93b32be
//   Random43/1/0: boundary 0xb9a953e47994593f -> 0xffd1c55ce888ef72, final_hash 0xb6e20a498ce1b25a -> 0x45393018e93b32be
//   Random45/1/1: boundary 0x81ba9360ff25c670 -> 0x32a1d85e85b93f0a, rows 0xe345a7e76585b1de -> 0xebcfcdf78cd848a5, final_hash 0x6c13a376f0a1a840 -> 0x56b0e295081820c0
//   Random45/1/0: boundary 0x81ba9360ff25c670 -> 0x32a1d85e85b93f0a, final_hash 0x6c13a376f0a1a840 -> 0x56b0e295081820c0
// Current execution order corrections move these runs' trades (integrated source rules: the behaviour half of
// the lane's hash commit 9f7a025c, which says why each moves; harvested the
// same way on the integrated tree, every value equal to the lane's). Their
// hash values, and those of the other runs the lane's new fold moves, move
// once, in the integrated source rules v19 hash correction:
//   CalcOnFills/0/1: trades 0x4603f8c446ca5c1e -> 0x0b9be2eee5282e84
//   CalcOnFills/0/0: trades 0x4603f8c446ca5c1e -> 0x0b9be2eee5282e84
//   Random10/0/1: trades 0x274b98362186a62f -> 0xe335d30ff30abed4, boundary_count 70 -> 69, trade_count 23 -> 22
//   Random10/0/0: trades 0x274b98362186a62f -> 0xe335d30ff30abed4, boundary_count 70 -> 69, trade_count 23 -> 22
//   Random22/0/1: trades 0x603c10590ec68778 -> 0x87be32daa84c6426
//   Random22/0/0: trades 0x603c10590ec68778 -> 0x87be32daa84c6426
// Source hash cleanup moves these runs' trade digests and counts (integrated source rules: the
// behaviour half of its hash step ab297364, harvested on the integrated tree
// with this TU's own switch): E19 books every lot's excursions from the
// kernel's sampler, which the trade digest folds, and P10 reserves a default
// FIFO strategy.exit(from_entry)'s own entry quantity. Their hash values move
// once, in the integrated source rules v19 hash correction (140 runs):
//   CalcOnFills/0/1: trades 0x0b9be2eee5282e84 -> 0x87698c8f4050ce14, boundary_count 57 -> 55, trade_count 10 -> 8 (a run an earlier pick had moved too)
//   CalcOnFills/0/0: trades 0x0b9be2eee5282e84 -> 0x87698c8f4050ce14, boundary_count 57 -> 55, trade_count 10 -> 8 (a run an earlier pick had moved too)
//   CalcOnFills/1/1: trades 0x57aa00467e66c075 -> 0xa16d17de4933efda, boundary_count 54 -> 52, trade_count 8 -> 6
//   CalcOnFills/1/0: trades 0x57aa00467e66c075 -> 0xa16d17de4933efda, boundary_count 54 -> 52, trade_count 8 -> 6
//   CloseOrders/0/1: trades 0x36ebbdb119ff2815 -> 0xbc944a52841481b1
//   CloseOrders/0/0: trades 0x36ebbdb119ff2815 -> 0xbc944a52841481b1
//   CloseOrders/1/1: trades 0x8261dcdcaf8f5751 -> 0x4cdcb678c06d1a59
//   CloseOrders/1/0: trades 0x8261dcdcaf8f5751 -> 0x4cdcb678c06d1a59
//   Random01/0/1: trades 0x71cab0c731b4168d -> 0xf2ae7ef9674d4425 (a run an earlier pick had moved too)
//   Random01/0/0: trades 0x71cab0c731b4168d -> 0xf2ae7ef9674d4425 (a run an earlier pick had moved too)
//   Random01/1/1: trades 0xee55d992ca5fbe97 -> 0x64f480bfff90f76a (a run an earlier pick had moved too)
//   Random01/1/0: trades 0xee55d992ca5fbe97 -> 0x64f480bfff90f76a (a run an earlier pick had moved too)
//   Random02/0/1: trades 0xec986a4dcdf52208 -> 0x41793244d920be3d
//   Random02/0/0: trades 0xec986a4dcdf52208 -> 0x41793244d920be3d
//   Random02/1/1: trades 0x95d130f42b9a5776 -> 0x31c2efb8bb736f56
//   Random02/1/0: trades 0x95d130f42b9a5776 -> 0x31c2efb8bb736f56
//   Random03/0/1: trades 0x922d2ca744f5f225 -> 0x8bd01a3594893c29, trade_count 12 -> 11
//   Random03/0/0: trades 0x922d2ca744f5f225 -> 0x8bd01a3594893c29, trade_count 12 -> 11
//   Random03/1/1: trades 0xe213d492a23dfa58 -> 0xde85b8fe81a28e59, trade_count 12 -> 11
//   Random03/1/0: trades 0xe213d492a23dfa58 -> 0xde85b8fe81a28e59, trade_count 12 -> 11
//   Random04/0/1: trades 0xc687874028817a5b -> 0x38df0af477021418
//   Random04/0/0: trades 0xc687874028817a5b -> 0x38df0af477021418
//   Random04/1/1: trades 0x37389353e6ac8bae -> 0x28a43578727c43b5
//   Random04/1/0: trades 0x37389353e6ac8bae -> 0x28a43578727c43b5
//   Random05/0/1: trades 0x5da77f8971db3d7a -> 0x3d4c3aae7bbc3b85 (a run an earlier pick had moved too)
//   Random05/0/0: trades 0x5da77f8971db3d7a -> 0x3d4c3aae7bbc3b85 (a run an earlier pick had moved too)
//   Random05/1/1: trades 0xdf770d465571b020 -> 0xc83a1288cfd7ee4d (a run an earlier pick had moved too)
//   Random05/1/0: trades 0xdf770d465571b020 -> 0xc83a1288cfd7ee4d (a run an earlier pick had moved too)
//   Random06/0/1: trades 0xb724c9aadc73f827 -> 0x19f4b2ac9f3f76f7
//   Random06/0/0: trades 0xb724c9aadc73f827 -> 0x19f4b2ac9f3f76f7
//   Random06/1/1: trades 0xb1c8ba35c0dd393d -> 0x3561041c80b6994f
//   Random06/1/0: trades 0xb1c8ba35c0dd393d -> 0x3561041c80b6994f
//   Random07/0/1: trades 0x93cafb8ccdf82d3f -> 0x67ce7c56c16f12a7
//   Random07/0/0: trades 0x93cafb8ccdf82d3f -> 0x67ce7c56c16f12a7
//   Random07/1/1: trades 0xf516d07702627571 -> 0x9cbc1f07c0648d08
//   Random07/1/0: trades 0xf516d07702627571 -> 0x9cbc1f07c0648d08
//   Random08/0/1: trades 0x1d5e1165b05daf8f -> 0x68ebab74d498abed
//   Random08/0/0: trades 0x1d5e1165b05daf8f -> 0x68ebab74d498abed
//   Random08/1/1: trades 0x7f7cc33b43e81cae -> 0x84ec2499efb30a9e
//   Random08/1/0: trades 0x7f7cc33b43e81cae -> 0x84ec2499efb30a9e
//   Random09/0/1: trades 0x8abae7302d7911be -> 0xcda6a598aa82b5f0
//   Random09/0/0: trades 0x8abae7302d7911be -> 0xcda6a598aa82b5f0
//   Random09/1/1: trades 0x99aae055f2d8091d -> 0x86b2bbc1465372d7
//   Random09/1/0: trades 0x99aae055f2d8091d -> 0x86b2bbc1465372d7
//   Random10/0/1: trades 0xe335d30ff30abed4 -> 0xc9ae66b6356d2649, trade_count 22 -> 23 (P10 on the book PAR-ORDERS' and PAR-ORDERS-2's rules leave: the FIFO exit Y reserves its entry's own unit and the reversal closes the rest, one row more)
//   Random10/0/0: trades 0xe335d30ff30abed4 -> 0xc9ae66b6356d2649, trade_count 22 -> 23 (P10 on the book PAR-ORDERS' and PAR-ORDERS-2's rules leave: the FIFO exit Y reserves its entry's own unit and the reversal closes the rest, one row more)
//   Random10/1/1: trades 0x5dcb9b87576b70ed -> 0x724c585ad13c935d, trade_count 22 -> 23 (a run an earlier pick had moved too)
//   Random10/1/0: trades 0x5dcb9b87576b70ed -> 0x724c585ad13c935d, trade_count 22 -> 23 (a run an earlier pick had moved too)
//   Random12/0/1: trades 0x9ec5e7b69521e874 -> 0xf60b6b66546787a7
//   Random12/0/0: trades 0x9ec5e7b69521e874 -> 0xf60b6b66546787a7
//   Random12/1/1: trades 0xf2c6cada55accbe3 -> 0xfc32c809c37c8290
//   Random12/1/0: trades 0xf2c6cada55accbe3 -> 0xfc32c809c37c8290
//   Random13/0/1: trades 0x7f720ad1034d2991 -> 0x9b711a1ad7f0af2b (a run an earlier pick had moved too)
//   Random13/0/0: trades 0x7f720ad1034d2991 -> 0x9b711a1ad7f0af2b (a run an earlier pick had moved too)
//   Random13/1/1: trades 0xfe702e1eb2f469c0 -> 0x78cbd8f6435e4796 (a run an earlier pick had moved too)
//   Random13/1/0: trades 0xfe702e1eb2f469c0 -> 0x78cbd8f6435e4796 (a run an earlier pick had moved too)
//   Random15/0/1: trades 0xa729d04861d8f487 -> 0xc7b14196e7b743c6, trade_count 11 -> 12
//   Random15/0/0: trades 0xa729d04861d8f487 -> 0xc7b14196e7b743c6, trade_count 11 -> 12
//   Random15/1/1: trades 0xeabf56d064294b39 -> 0x9e6d92b9d40ff818, trade_count 11 -> 12
//   Random15/1/0: trades 0xeabf56d064294b39 -> 0x9e6d92b9d40ff818, trade_count 11 -> 12
//   Random16/0/1: trades 0xf751fbce2a822df8 -> 0x6889115fd9a0fe41, trade_count 17 -> 15
//   Random16/0/0: trades 0xf751fbce2a822df8 -> 0x6889115fd9a0fe41, trade_count 17 -> 15
//   Random16/1/1: trades 0xeb8b68e57975e307 -> 0x552b70400304fd25, trade_count 17 -> 15
//   Random16/1/0: trades 0xeb8b68e57975e307 -> 0x552b70400304fd25, trade_count 17 -> 15
//   Random17/0/1: trades 0xf5006d7b3dcd5c43 -> 0xf3e62779123d7565
//   Random17/0/0: trades 0xf5006d7b3dcd5c43 -> 0xf3e62779123d7565
//   Random17/1/1: trades 0x364d848056b18418 -> 0x5814b347681cd974
//   Random17/1/0: trades 0x364d848056b18418 -> 0x5814b347681cd974
//   Random18/0/1: trades 0x946751d8a6dd7292 -> 0x5f03c99e6854a46a
//   Random18/0/0: trades 0x946751d8a6dd7292 -> 0x5f03c99e6854a46a
//   Random18/1/1: trades 0x946751d8a6dd7292 -> 0x5f03c99e6854a46a
//   Random18/1/0: trades 0x946751d8a6dd7292 -> 0x5f03c99e6854a46a
//   Random19/0/1: trades 0xcfd0b979ead5a43c -> 0x95d7b888983ad8e6
//   Random19/0/0: trades 0xcfd0b979ead5a43c -> 0x95d7b888983ad8e6
//   Random20/0/1: trades 0x35a6da11cd35b29c -> 0x3e0974d0ca2bfa0b
//   Random20/0/0: trades 0x35a6da11cd35b29c -> 0x3e0974d0ca2bfa0b
//   Random20/1/1: trades 0xafad93e39c8617d9 -> 0x1cd39188275caa5d
//   Random20/1/0: trades 0xafad93e39c8617d9 -> 0x1cd39188275caa5d
//   Random21/0/1: trades 0x0571605cf9e50eb1 -> 0xbc89178a735678f6 (a run an earlier pick had moved too)
//   Random21/0/0: trades 0x0571605cf9e50eb1 -> 0xbc89178a735678f6 (a run an earlier pick had moved too)
//   Random21/1/1: trades 0x20e23c0060589e5e -> 0x0cb28a314aa970ae (a run an earlier pick had moved too)
//   Random21/1/0: trades 0x20e23c0060589e5e -> 0x0cb28a314aa970ae (a run an earlier pick had moved too)
//   Random22/0/1: trades 0x87be32daa84c6426 -> 0xedb01aeb6057c25b (a run an earlier pick had moved too)
//   Random22/0/0: trades 0x87be32daa84c6426 -> 0xedb01aeb6057c25b (a run an earlier pick had moved too)
//   Random22/1/1: trades 0x29259a278cc3600b -> 0x70ac53cf16690a86
//   Random22/1/0: trades 0x29259a278cc3600b -> 0x70ac53cf16690a86
//   Random27/0/1: trades 0x3c0165d3836f406a -> 0xbfe2f70bda5f466d
//   Random27/0/0: trades 0x3c0165d3836f406a -> 0xbfe2f70bda5f466d
//   Random27/1/1: trades 0x97addcfee41a4dd8 -> 0x0bb88d26b3dc8cc1
//   Random27/1/0: trades 0x97addcfee41a4dd8 -> 0x0bb88d26b3dc8cc1
//   Random28/0/1: trades 0xc447f3f5058cd81b -> 0x7ee366b7feceed4e
//   Random28/0/0: trades 0xc447f3f5058cd81b -> 0x7ee366b7feceed4e
//   Random31/1/1: trades 0x2569d07bfd939198 -> 0xc42eba994cb3bc7f
//   Random31/1/0: trades 0x2569d07bfd939198 -> 0xc42eba994cb3bc7f
//   Random32/0/1: trades 0x4994badb687c8750 -> 0xb5c0211fafc19569, trade_count 19 -> 18
//   Random32/0/0: trades 0x4994badb687c8750 -> 0xb5c0211fafc19569, trade_count 19 -> 18
//   Random33/0/1: trades 0xf8d13762bc3ab9c0 -> 0xb69ec34fc873583a
//   Random33/0/0: trades 0xf8d13762bc3ab9c0 -> 0xb69ec34fc873583a
//   Random33/1/1: trades 0xca5862380ffcef2f -> 0xa51cad1078866f00
//   Random33/1/0: trades 0xca5862380ffcef2f -> 0xa51cad1078866f00
//   Random35/0/1: trades 0xa8b1e0f14c6cc49a -> 0x2e59ea5f57457b34
//   Random35/0/0: trades 0xa8b1e0f14c6cc49a -> 0x2e59ea5f57457b34
//   Random35/1/1: trades 0xb2b344c283516d30 -> 0xf9dd1b1a0c3d9f6a
//   Random35/1/0: trades 0xb2b344c283516d30 -> 0xf9dd1b1a0c3d9f6a
//   Random36/0/1: trades 0x24bf064fe8416ffd -> 0x71b837070cbf3386 (a run an earlier pick had moved too)
//   Random36/0/0: trades 0x24bf064fe8416ffd -> 0x71b837070cbf3386 (a run an earlier pick had moved too)
//   Random36/1/1: trades 0x86d1b68c9a0453a2 -> 0xc91ddda9c3e46569 (a run an earlier pick had moved too)
//   Random36/1/0: trades 0x86d1b68c9a0453a2 -> 0xc91ddda9c3e46569 (a run an earlier pick had moved too)
//   Random37/0/1: trades 0x6b11a4e13499e50d -> 0x52bf39ca2f2765c6
//   Random37/0/0: trades 0x6b11a4e13499e50d -> 0x52bf39ca2f2765c6
//   Random37/1/1: trades 0x15dfd0d0fb5f649a -> 0x41de938f8a060981
//   Random37/1/0: trades 0x15dfd0d0fb5f649a -> 0x41de938f8a060981
//   Random38/0/1: trades 0x3a8c8a474889316e -> 0xe38062999cae5744
//   Random38/0/0: trades 0x3a8c8a474889316e -> 0xe38062999cae5744
//   Random38/1/1: trades 0x084c597474eaa400 -> 0x13e4cce8783da942
//   Random38/1/0: trades 0x084c597474eaa400 -> 0x13e4cce8783da942
//   Random40/0/1: trades 0x76e2d6a7f41b161c -> 0x78c15a2f88a24807
//   Random40/0/0: trades 0x76e2d6a7f41b161c -> 0x78c15a2f88a24807
//   Random40/1/1: trades 0x9a84d463fe03ec91 -> 0x41975079a7cc855b
//   Random40/1/0: trades 0x9a84d463fe03ec91 -> 0x41975079a7cc855b
//   Random41/0/1: trades 0x4b1ec3cc1bd0909c -> 0xf6e95f1e1a0264bc
//   Random41/0/0: trades 0x4b1ec3cc1bd0909c -> 0xf6e95f1e1a0264bc
//   Random41/1/1: trades 0x4b1ec3cc1bd0909c -> 0xf6e95f1e1a0264bc
//   Random41/1/0: trades 0x4b1ec3cc1bd0909c -> 0xf6e95f1e1a0264bc
//   Random42/0/1: trades 0x75b6953551fe9575 -> 0xd4d5dd88f1bc7129
//   Random42/0/0: trades 0x75b6953551fe9575 -> 0xd4d5dd88f1bc7129
//   Random42/1/1: trades 0xf736fbadc411c223 -> 0x292b9553961fa163
//   Random42/1/0: trades 0xf736fbadc411c223 -> 0x292b9553961fa163
//   Random44/0/1: trades 0x513c7ae44c865ec8 -> 0x316199af1a335dbf
//   Random44/0/0: trades 0x513c7ae44c865ec8 -> 0x316199af1a335dbf
//   Random44/1/1: trades 0x1a79f44215a3981e -> 0x9f0e22f8fb2632f6
//   Random44/1/0: trades 0x1a79f44215a3981e -> 0x9f0e22f8fb2632f6
//   Random45/0/1: trades 0xf543670d7cc61817 -> 0xf7b0f07cda17c110
//   Random45/0/0: trades 0xf543670d7cc61817 -> 0xf7b0f07cda17c110
//   Random45/1/1: trades 0xa2aef1f38f464b4d -> 0x797aff1ec9239dff
//   Random45/1/0: trades 0xa2aef1f38f464b4d -> 0x797aff1ec9239dff
//   Random48/0/1: trades 0x62a7be3a970dee6a -> 0xda74ceb1a9e7d904, trade_count 9 -> 8
//   Random48/0/0: trades 0x62a7be3a970dee6a -> 0xda74ceb1a9e7d904, trade_count 9 -> 8
//   Random48/1/1: trades 0xee7c0d61bfb7dd62 -> 0x0876fbb01d747e2d, trade_count 9 -> 8
//   Random48/1/0: trades 0xee7c0d61bfb7dd62 -> 0x0876fbb01d747e2d, trade_count 9 -> 8
// Cash-fee sizing moves these runs' trade digests (the behaviour half
// of its hash step 214c082c, harvested on the integrated tree with this TU's own
// switch): a percent-of-equity default quantity under a cash commission sizes
// from strategy.equity net of the open entries' fees, less its own order's fee.
// Random05/0/* had been moved by an earlier pick too. Their hash values move once,
// in the integrated v19 hash correction:
//   Random05/0/1: trades 0x3d4c3aae7bbc3b85 -> 0xf91857e72781f5ae
//   Random05/0/0: trades 0x3d4c3aae7bbc3b85 -> 0xf91857e72781f5ae
//   Random06/0/1: trades 0x19f4b2ac9f3f76f7 -> 0x75cd705050ee6ca5
//   Random06/0/0: trades 0x19f4b2ac9f3f76f7 -> 0x75cd705050ee6ca5
//   Random06/1/1: trades 0x3561041c80b6994f -> 0x5f84022dee0bd36f
//   Random06/1/0: trades 0x3561041c80b6994f -> 0x5f84022dee0bd36f
//   Random20/0/1: trades 0x3e0974d0ca2bfa0b -> 0x936a146fbbfb7d4b
//   Random20/0/0: trades 0x3e0974d0ca2bfa0b -> 0x936a146fbbfb7d4b
//   Random20/1/1: trades 0x1cd39188275caa5d -> 0x57a697ba56dd611e
//   Random20/1/0: trades 0x1cd39188275caa5d -> 0x57a697ba56dd611e
//   Random35/0/1: trades 0x2e59ea5f57457b34 -> 0x834764512474d77c
//   Random35/0/0: trades 0x2e59ea5f57457b34 -> 0x834764512474d77c
//   Random35/1/1: trades 0xf9dd1b1a0c3d9f6a -> 0xce2ab725ccda6ebd
//   Random35/1/0: trades 0xf9dd1b1a0c3d9f6a -> 0xce2ab725ccda6ebd
//   Random38/0/1: trades 0xe38062999cae5744 -> 0xac12ee6aa53f424c
//   Random38/0/0: trades 0xe38062999cae5744 -> 0xac12ee6aa53f424c
//   Random38/1/1: trades 0x13e4cce8783da942 -> 0xc6a0970cf0716d7c
//   Random38/1/0: trades 0x13e4cce8783da942 -> 0xc6a0970cf0716d7c
//   Random46/0/1: trades 0x8fe7667934a81f87 -> 0xfaba8060a07d20fd
//   Random46/0/0: trades 0x8fe7667934a81f87 -> 0xfaba8060a07d20fd
//   Random46/1/1: trades 0x8fe7667934a81f87 -> 0xfaba8060a07d20fd
//   Random46/1/0: trades 0x8fe7667934a81f87 -> 0xfaba8060a07d20fd
// expectation corrected (integrated source rules v19 hash correction, 680 values over 272 rows), because the integrated tree's picks move v19 hash values inside the unreleased epoch: source hash cleanup's hash step (the Pine host's excursion model leaves the source-layer fold; a FIFO exit reserves its own entry's quantity), the current execution order correction's new transient coof_fill_forced_ fold and the post-fill margin correction's post-fill margin waypoint and cash-fee sizing's hash step (the fold folds the sizing snapshot's strategy.equity where a percent-of-equity quantity under a cash fee is recorded); old values are the pins every pick since the pending-entry timestamp correction (1518fa8f) kept, harvested with this TU's own switch on the integrated tree and at every pick boundary; this host projects one fixed execution hash, so the continuation does not enter; the trades, the trade digest and the three counts did not move:
//   Quiet/0/1: boundary 0x1c2b2e37a44f6877ull -> 0xcd8d3ecb4d2c740aull, rows 0x81799b58f0e052b1ull -> 0xe6da4342a82c460cull, final_hash 0xe0aa4c0240939bcfull -> 0x458f1ecf00ef1d5cull [H-THIN]
//   Quiet/0/0: boundary 0x1c2b2e37a44f6877ull -> 0xcd8d3ecb4d2c740aull, final_hash 0xe0aa4c0240939bcfull -> 0x458f1ecf00ef1d5cull [H-THIN]
//   Quiet/1/1: boundary 0x0a542471817c0616ull -> 0x2a102759d268d84dull, rows 0x4210b9ca5a7d77e6ull -> 0x923a578d640d7fdbull, final_hash 0x2e91db500a83cbe9ull -> 0x6ca064a309be6bfaull [H-THIN]
//   Quiet/1/0: boundary 0x0a542471817c0616ull -> 0x2a102759d268d84dull, final_hash 0x2e91db500a83cbe9ull -> 0x6ca064a309be6bfaull [H-THIN]
//   HoldLongFull/0/1: boundary 0xbb82b8cd85ffaae1ull -> 0x2be6111eb08aff44ull, rows 0xae96abef4356f11full -> 0x37135fdf24860586ull, final_hash 0xbe87239166611559ull -> 0x6caa6506b43c5228ull [H-THIN]
//   HoldLongFull/0/0: boundary 0xbb82b8cd85ffaae1ull -> 0x2be6111eb08aff44ull, final_hash 0xbe87239166611559ull -> 0x6caa6506b43c5228ull [H-THIN]
//   HoldLongFull/1/1: boundary 0x83f82e6a0b0a5677ull -> 0x6da42e25a0445e57ull, rows 0x7700c6fdca38234full -> 0xa90a9669249de5f2ull, final_hash 0xb6f097b6a6318731ull -> 0x1fdb374b13f0dd9cull [H-THIN]
//   HoldLongFull/1/0: boundary 0x83f82e6a0b0a5677ull -> 0x6da42e25a0445e57ull, final_hash 0xb6f097b6a6318731ull -> 0x1fdb374b13f0dd9cull [H-THIN]
//   MarginCalls/0/1: boundary 0x3633b5fd46e3ee1eull -> 0x9ffada7afff423a5ull, rows 0x35e47773037c0f4dull -> 0xf1451bf046aea2aeull, final_hash 0x64d4054219e25f2full -> 0xd58658d95c54acbeull [H-THIN]
//   MarginCalls/0/0: boundary 0x3633b5fd46e3ee1eull -> 0x9ffada7afff423a5ull, final_hash 0x64d4054219e25f2full -> 0xd58658d95c54acbeull [H-THIN]
//   MarginCalls/1/1: boundary 0x96ca6ef83164c685ull -> 0x548dd443b38f74b0ull, rows 0x4b1bc134021b04cbull -> 0xfdd852b37b07d408ull, final_hash 0xc10c1fc9e88e7c23ull -> 0x76f99b20ecd7e68cull [H-THIN]
//   MarginCalls/1/0: boundary 0x96ca6ef83164c685ull -> 0x548dd443b38f74b0ull, final_hash 0xc10c1fc9e88e7c23ull -> 0x76f99b20ecd7e68cull [H-THIN]
//   MarginCallCycles/0/1: boundary 0x38656d5e12929625ull -> 0x53630c222ae9b1a8ull, rows 0x5c4aa443e8e76ef9ull -> 0x26e80eef46f3b822ull, final_hash 0x55f80f5340e670b7ull -> 0x9dea3ea1d3cbc012ull [H-THIN]
//   MarginCallCycles/0/0: boundary 0x38656d5e12929625ull -> 0x53630c222ae9b1a8ull, final_hash 0x55f80f5340e670b7ull -> 0x9dea3ea1d3cbc012ull [H-THIN]
//   MarginCallCycles/1/1: boundary 0xc969906a8f7b57bbull -> 0xd66af1875ed2e747ull, rows 0x67e6e63eb71a661cull -> 0xffa2470471097d1dull, final_hash 0x8e9e930063b52698ull -> 0x22ec1fab2742fa75ull [H-THIN]
//   MarginCallCycles/1/0: boundary 0xc969906a8f7b57bbull -> 0xd66af1875ed2e747ull, final_hash 0x8e9e930063b52698ull -> 0x22ec1fab2742fa75ull [H-THIN]
//   Bracket/0/1: boundary 0x5ceffdf162a625baull -> 0xaeddc0d29a30f3f7ull, rows 0x2c0b9b25e51c3426ull -> 0xd324958e0a8a53deull, final_hash 0xb62be9f335a690fbull -> 0xef163ce5ad81ccceull [H-THIN]
//   Bracket/0/0: boundary 0x5ceffdf162a625baull -> 0xaeddc0d29a30f3f7ull, final_hash 0xb62be9f335a690fbull -> 0xef163ce5ad81ccceull [H-THIN]
//   Bracket/1/1: boundary 0x53093fd52be58e6aull -> 0xdb519033b2a6887bull, rows 0x26c6fc455e7a9e3full -> 0xb2b3be51c614016dull, final_hash 0x2fbb7d2d1228c959ull -> 0x488b102fb534087cull [H-THIN]
//   Bracket/1/0: boundary 0x53093fd52be58e6aull -> 0xdb519033b2a6887bull, final_hash 0x2fbb7d2d1228c959ull -> 0x488b102fb534087cull [H-THIN]
//   Trail/0/1: boundary 0xa09d959161ab83b5ull -> 0xa901a158196e8e90ull, rows 0x6db293f4d9ba407eull -> 0x3bf9ee1972d44776ull, final_hash 0xf9e526fb6a079950ull -> 0xf1d8827b0b6f8fcfull [H-THIN]
//   Trail/0/0: boundary 0xa09d959161ab83b5ull -> 0xa901a158196e8e90ull, final_hash 0xf9e526fb6a079950ull -> 0xf1d8827b0b6f8fcfull [H-THIN]
//   Trail/1/1: boundary 0x2a39cc8c834a5287ull -> 0xb23147b5951428e2ull, rows 0xe23d175bdbe6d254ull -> 0x4f409e92b7a0d98aull, final_hash 0xffac0df8a2dbc19eull -> 0x2716f35c358b7145ull [H-THIN]
//   Trail/1/0: boundary 0x2a39cc8c834a5287ull -> 0xb23147b5951428e2ull, final_hash 0xffac0df8a2dbc19eull -> 0x2716f35c358b7145ull [H-THIN]
//   DualStops/0/1: boundary 0xf53e1aa110098577ull -> 0x29701bba6d7182b5ull, rows 0xa45979a387e09947ull -> 0xf109235082c1860eull, final_hash 0x9d20a3a0e3c4b991ull -> 0x34452d46a85f96c6ull [H-THIN]
//   DualStops/0/0: boundary 0xf53e1aa110098577ull -> 0x29701bba6d7182b5ull, final_hash 0x9d20a3a0e3c4b991ull -> 0x34452d46a85f96c6ull [H-THIN]
//   DualStops/1/1: boundary 0xd56451041c2c2c4full -> 0x86f9654dc6f8ed22ull, rows 0x3525fdbfa98d36bcull -> 0x4393ede3dede0436ull, final_hash 0x0e2c1cdfb96b6301ull -> 0x1bfce4a56d0314f2ull [H-THIN]
//   DualStops/1/0: boundary 0xd56451041c2c2c4full -> 0x86f9654dc6f8ed22ull, final_hash 0x0e2c1cdfb96b6301ull -> 0x1bfce4a56d0314f2ull [H-THIN]
//   InvertedStops/0/1: boundary 0xa3daa491b43f22e9ull -> 0xeb8c3dfbd9d273a2ull, rows 0x054c4b8ef1709dc3ull -> 0xb7ecf902b2ff0befull, final_hash 0x056329caffb5a22eull -> 0x1993f824c35e154dull [H-THIN]
//   InvertedStops/0/0: boundary 0xa3daa491b43f22e9ull -> 0xeb8c3dfbd9d273a2ull, final_hash 0x056329caffb5a22eull -> 0x1993f824c35e154dull [H-THIN]
//   InvertedStops/1/1: boundary 0x9b50fac734e90657ull -> 0x976cbd72b16fcb6full, rows 0x2d65179a434eebf0ull -> 0xe49f3d6c9fe39f5bull, final_hash 0xab655e08a941e123ull -> 0x69e468caa11329ccull [H-THIN]
//   InvertedStops/1/0: boundary 0x9b50fac734e90657ull -> 0x976cbd72b16fcb6full, final_hash 0xab655e08a941e123ull -> 0x69e468caa11329ccull [H-THIN]
//   PendingParent/0/1: boundary 0x47212775031c61c2ull -> 0xc2b9247123313aceull, rows 0xfd5dbde93e8d520aull -> 0xa8f42cb39e1aeff3ull, final_hash 0xe74974df53ef097aull -> 0xfbf54246d7baccdaull [H-THIN]
//   PendingParent/0/0: boundary 0x47212775031c61c2ull -> 0xc2b9247123313aceull, final_hash 0xe74974df53ef097aull -> 0xfbf54246d7baccdaull [H-THIN]
//   PendingParent/1/1: boundary 0x08f4fa130f86a0daull -> 0xcb795828e625815full, rows 0xbd725b4c1d8be787ull -> 0x808c94697e2231bdull, final_hash 0x27cdc3dedee10a56ull -> 0x0f9d2bb1d6492d5aull [H-THIN]
//   PendingParent/1/0: boundary 0x08f4fa130f86a0daull -> 0xcb795828e625815full, final_hash 0x27cdc3dedee10a56ull -> 0x0f9d2bb1d6492d5aull [H-THIN]
//   GappedAdd/0/1: boundary 0x8bd71987fffc51e9ull -> 0x2aa05060cf893d51ull, rows 0x42f9dd5f352155d8ull -> 0xca15382fd8d71504ull, final_hash 0xaa98c069e5a019a7ull -> 0x53a5ed59712f1502ull [H-THIN]
//   GappedAdd/0/0: boundary 0x8bd71987fffc51e9ull -> 0x2aa05060cf893d51ull, final_hash 0xaa98c069e5a019a7ull -> 0x53a5ed59712f1502ull [H-THIN]
//   GappedAdd/1/1: boundary 0x7b93202bd79c1393ull -> 0x1de2b53c2e69ae04ull, rows 0xa4421baf09234dd7ull -> 0xb77b870b1ef756a3ull, final_hash 0xe086e35f4f128b46ull -> 0xc471e2ce0ce5b5b7ull [H-THIN]
//   GappedAdd/1/0: boundary 0x7b93202bd79c1393ull -> 0x1de2b53c2e69ae04ull, final_hash 0xe086e35f4f128b46ull -> 0xc471e2ce0ce5b5b7ull [H-THIN]
//   DeclinedReversal/0/1: boundary 0xfcb9145b39ec7b5aull -> 0x5dc519d25cd8e456ull, rows 0xbbddf0514f17aef7ull -> 0xcd770d65bdeb5e28ull, final_hash 0x764450acb0596bfcull -> 0xacfb010f8ef2c1dbull [H-THIN]
//   DeclinedReversal/0/0: boundary 0xfcb9145b39ec7b5aull -> 0x5dc519d25cd8e456ull, final_hash 0x764450acb0596bfcull -> 0xacfb010f8ef2c1dbull [H-THIN]
//   DeclinedReversal/1/1: boundary 0x4a1378eba012ef40ull -> 0x506c2023d62a4e6full, rows 0x16ea86de895d5b40ull -> 0xe0eb2dae405533f4ull, final_hash 0x14734f0e113371e4ull -> 0x980a839868ba5b97ull [H-THIN]
//   DeclinedReversal/1/0: boundary 0x4a1378eba012ef40ull -> 0x506c2023d62a4e6full, final_hash 0x14734f0e113371e4ull -> 0x980a839868ba5b97ull [H-THIN]
//   CalcOnFills/0/1: boundary 0x7641907936993779ull -> 0xbd9feba11a355c84ull, rows 0x3777fe6ece242880ull -> 0xbd62a54cd2c27075ull, final_hash 0x2583ce2bc6a3c1d9ull -> 0x8e716ca55979f5e4ull [PAR-ORDERS-2, H-THIN]
//   CalcOnFills/0/0: boundary 0x7641907936993779ull -> 0xbd9feba11a355c84ull, final_hash 0x2583ce2bc6a3c1d9ull -> 0x8e716ca55979f5e4ull [PAR-ORDERS-2, H-THIN]
//   CalcOnFills/1/1: boundary 0xd120e8fefb0dc236ull -> 0x0e2860d938b1d36dull, rows 0xdbb28de374d30bc3ull -> 0xfe826221acbd42c3ull, final_hash 0xad6e26cf69199431ull -> 0x1ae91d50d6762fd0ull [PAR-ORDERS-2, H-THIN]
//   CalcOnFills/1/0: boundary 0xd120e8fefb0dc236ull -> 0x0e2860d938b1d36dull, final_hash 0xad6e26cf69199431ull -> 0x1ae91d50d6762fd0ull [PAR-ORDERS-2, H-THIN]
//   CloseOrders/0/1: boundary 0x78ff3352f7085436ull -> 0xb27e9cfcbfee41d3ull, rows 0x896bcdcf15c8a4c6ull -> 0x0033c4a6a644f0ddull, final_hash 0x8e67de695bfb2c60ull -> 0xbedbc1183b7526a1ull [H-THIN]
//   CloseOrders/0/0: boundary 0x78ff3352f7085436ull -> 0xb27e9cfcbfee41d3ull, final_hash 0x8e67de695bfb2c60ull -> 0xbedbc1183b7526a1ull [H-THIN]
//   CloseOrders/1/1: boundary 0xe00ae8be3caf3315ull -> 0xff96b9591f72f309ull, rows 0x2584350c36f68309ull -> 0x5aaa3b2f562a501dull, final_hash 0xa998448999ff9b1eull -> 0xc542c7fb8bb5559dull [H-THIN]
//   CloseOrders/1/0: boundary 0xe00ae8be3caf3315ull -> 0xff96b9591f72f309ull, final_hash 0xa998448999ff9b1eull -> 0xc542c7fb8bb5559dull [H-THIN]
//   CloseOrdersSlipped/0/1: boundary 0x58e9160429c03bcaull -> 0xc2834ef9bd74b55full, rows 0xd3632e32e35ef626ull -> 0xb1042b50a92de9a0ull, final_hash 0x13f82da0279b5836ull -> 0x6c12422a13b3f077ull [H-THIN]
//   CloseOrdersSlipped/0/0: boundary 0x58e9160429c03bcaull -> 0xc2834ef9bd74b55full, final_hash 0x13f82da0279b5836ull -> 0x6c12422a13b3f077ull [H-THIN]
//   CloseOrdersSlipped/1/1: boundary 0x3507072a3e435b83ull -> 0x71906fcd647a169full, rows 0xc5d77a9b36fdec85ull -> 0xa2710dbb1c8a57edull, final_hash 0xc7b132391c547427ull -> 0x0330185649c756c2ull [H-THIN]
//   CloseOrdersSlipped/1/0: boundary 0x3507072a3e435b83ull -> 0x71906fcd647a169full, final_hash 0xc7b132391c547427ull -> 0x0330185649c756c2ull [H-THIN]
//   IntradayLoss/0/1: boundary 0x644e48072a025ba8ull -> 0x8a9bd5dd1429352eull, rows 0x0421711a90fdf429ull -> 0x616b96966292e8adull, final_hash 0xecca5625486ab2e1ull -> 0xc14ffe9c379fbee2ull [H-THIN]
//   IntradayLoss/0/0: boundary 0x644e48072a025ba8ull -> 0x8a9bd5dd1429352eull, final_hash 0xecca5625486ab2e1ull -> 0xc14ffe9c379fbee2ull [H-THIN]
//   IntradayLoss/1/1: boundary 0xce3032bd544d7840ull -> 0x1a92d1a03b233c6cull, rows 0x4e9d2d333bd5f470ull -> 0x3382648892a694c4ull, final_hash 0x4e071c66b57dfeaeull -> 0x66f4f2fe8b455019ull [H-THIN]
//   IntradayLoss/1/0: boundary 0xce3032bd544d7840ull -> 0x1a92d1a03b233c6cull, final_hash 0x4e071c66b57dfeaeull -> 0x66f4f2fe8b455019ull [H-THIN]
//   IntradayCapDeferred/0/1: boundary 0x93a814e5f6e8feb7ull -> 0xde19edf4087b930dull, rows 0xbbbb2712dbbd9ac8ull -> 0x560de539b138ea41ull, final_hash 0x77c142bb11eab624ull -> 0x7730e7fe703663edull [H-THIN]
//   IntradayCapDeferred/0/0: boundary 0x93a814e5f6e8feb7ull -> 0xde19edf4087b930dull, final_hash 0x77c142bb11eab624ull -> 0x7730e7fe703663edull [H-THIN]
//   IntradayCapDeferred/1/1: boundary 0xe23e69831f88d404ull -> 0x293bdcc491ae22d7ull, rows 0x63469b00b6747db8ull -> 0xd165d92830916a1cull, final_hash 0x72de8fef40c4c89bull -> 0x7ba4fe8defa15d4aull [H-THIN]
//   IntradayCapDeferred/1/0: boundary 0xe23e69831f88d404ull -> 0x293bdcc491ae22d7ull, final_hash 0x72de8fef40c4c89bull -> 0x7ba4fe8defa15d4aull [H-THIN]
//   PreopenSlice/0/1: boundary 0x9f401876dd941c1full -> 0xcbc8fb1ba9d83481ull, rows 0xbbce87ebf0d3f638ull -> 0xbe57d9275ae9e2bbull, final_hash 0xf73c6812e8dd0f92ull -> 0x62f97adf60eb373full [H-THIN]
//   PreopenSlice/0/0: boundary 0x9f401876dd941c1full -> 0xcbc8fb1ba9d83481ull, final_hash 0xf73c6812e8dd0f92ull -> 0x62f97adf60eb373full [H-THIN]
//   PreopenSlice/1/1: boundary 0x98345cf423b84f80ull -> 0xadcfe58d853cedfcull, rows 0x36db489e43fd8218ull -> 0xecc971145edced41ull, final_hash 0xa5916c1cffd7bae0ull -> 0x94fff9b38c7f1bd5ull [H-THIN]
//   PreopenSlice/1/0: boundary 0x98345cf423b84f80ull -> 0xadcfe58d853cedfcull, final_hash 0xa5916c1cffd7bae0ull -> 0x94fff9b38c7f1bd5ull [H-THIN]
//   SameBarBatch/0/1: boundary 0xcfa0ce2dfed4b2e4ull -> 0x85b57cf2c67fbdd6ull, rows 0x7de7b618b505f51eull -> 0xdf711eb77d489011ull, final_hash 0x0bb34499121582afull -> 0x77819f662ca36048ull [H-THIN]
//   SameBarBatch/0/0: boundary 0xcfa0ce2dfed4b2e4ull -> 0x85b57cf2c67fbdd6ull, final_hash 0x0bb34499121582afull -> 0x77819f662ca36048ull [H-THIN]
//   SameBarBatch/1/1: boundary 0x4557f9683348bf23ull -> 0x5d280dcf47a7af5bull, rows 0x79d43d1295ddc801ull -> 0x987f9a54f93d934eull, final_hash 0x26a5e7a6d5104dbcull -> 0x6a0ac704a36bef57ull [H-THIN]
//   SameBarBatch/1/0: boundary 0x4557f9683348bf23ull -> 0x5d280dcf47a7af5bull, final_hash 0x26a5e7a6d5104dbcull -> 0x6a0ac704a36bef57ull [H-THIN]
//   CommissionedShort/0/1: boundary 0x18b476bd2a3db96dull -> 0xc73e33b30bf09c29ull, rows 0x54b6ba2e7a2e11c2ull -> 0x26a3e6d04263ad27ull, final_hash 0x48a9193b2c1c1118ull -> 0xeb0d9ea9f0bdfd4bull [H-THIN]
//   CommissionedShort/0/0: boundary 0x18b476bd2a3db96dull -> 0xc73e33b30bf09c29ull, final_hash 0x48a9193b2c1c1118ull -> 0xeb0d9ea9f0bdfd4bull [H-THIN]
//   CommissionedShort/1/1: boundary 0xb24ff7e17f80c347ull -> 0x350b092698bdf8fdull, rows 0x20608b72a057ada4ull -> 0x3fe25a6001c6c4feull, final_hash 0x3ef1eaec89e6430dull -> 0xd73d8e053dbf5cd2ull [H-THIN]
//   CommissionedShort/1/0: boundary 0xb24ff7e17f80c347ull -> 0x350b092698bdf8fdull, final_hash 0x3ef1eaec89e6430dull -> 0xd73d8e053dbf5cd2ull [H-THIN]
//   AccountFx/0/1: boundary 0xaeec7af5859fe6b3ull -> 0xd27340484425ff52ull, rows 0x37039a16e8c77a7bull -> 0x4e596d61c552597eull, final_hash 0x2a28b4e61cd5cbbcull -> 0xea884b09a27ea73bull [H-THIN]
//   AccountFx/0/0: boundary 0xaeec7af5859fe6b3ull -> 0xd27340484425ff52ull, final_hash 0x2a28b4e61cd5cbbcull -> 0xea884b09a27ea73bull [H-THIN]
//   Stream/0/1: boundary 0x49574a22705f52c0ull -> 0x4f42bff80af50865ull, rows 0x3cade1c0a6b65b75ull -> 0xca31c77c5a63ae01ull, final_hash 0x8c9bb935bf0c32daull -> 0xeb75594695696b2full [H-THIN]
//   Stream/0/0: boundary 0x49574a22705f52c0ull -> 0x4f42bff80af50865ull, final_hash 0x8c9bb935bf0c32daull -> 0xeb75594695696b2full [H-THIN]
//   Random01/0/1: boundary 0xfa3864e9f5f3a619ull -> 0xe7fdfddc42a2ae75ull, rows 0x22da84303f34b121ull -> 0x0b38785d82bc8fe6ull, final_hash 0xa142013345fb25ddull -> 0x16fe00b5a88e8ff2ull [H-THIN]
//   Random01/0/0: boundary 0xfa3864e9f5f3a619ull -> 0xe7fdfddc42a2ae75ull, final_hash 0xa142013345fb25ddull -> 0x16fe00b5a88e8ff2ull [H-THIN]
//   Random01/1/1: boundary 0xfdafd368c22a3bb4ull -> 0x64e7087d99c04c46ull, rows 0x30ace005c5ea2e1bull -> 0x1c0e119f02f64ddeull, final_hash 0xb44a05ed46f5109dull -> 0xb0114372fd93a01cull [H-THIN]
//   Random01/1/0: boundary 0xfdafd368c22a3bb4ull -> 0x64e7087d99c04c46ull, final_hash 0xb44a05ed46f5109dull -> 0xb0114372fd93a01cull [H-THIN]
//   Random02/0/1: boundary 0xf933c58464603966ull -> 0x8a2b805556d22659ull, rows 0x8549ba7d7e735482ull -> 0xce086fbf3b8296e5ull, final_hash 0xd9870babe5d18626ull -> 0x5221fce916020c33ull [PAR-ORDERS-2, H-THIN]
//   Random02/0/0: boundary 0xf933c58464603966ull -> 0x8a2b805556d22659ull, final_hash 0xd9870babe5d18626ull -> 0x5221fce916020c33ull [PAR-ORDERS-2, H-THIN]
//   Random02/1/1: boundary 0x25ba5f1040df3b56ull -> 0x844819f3aaccd232ull, rows 0x1593a8e96a0c90a9ull -> 0x74fc5a6e6a256e36ull, final_hash 0x0fb50af38c25c54dull -> 0x089086fe02b53049ull [PAR-ORDERS-2, H-THIN]
//   Random02/1/0: boundary 0x25ba5f1040df3b56ull -> 0x844819f3aaccd232ull, final_hash 0x0fb50af38c25c54dull -> 0x089086fe02b53049ull [PAR-ORDERS-2, H-THIN]
//   Random03/0/1: boundary 0xb5a3f885ba0143fdull -> 0x2dad9d24e763c932ull, rows 0xd91b7712cc62209bull -> 0xa3f6fa59cf96ba52ull, final_hash 0xd93ef819aff693f3ull -> 0xeb202b23d902f8b8ull [H-THIN]
//   Random03/0/0: boundary 0xb5a3f885ba0143fdull -> 0x2dad9d24e763c932ull, final_hash 0xd93ef819aff693f3ull -> 0xeb202b23d902f8b8ull [H-THIN]
//   Random03/1/1: boundary 0x36230659e7bf570eull -> 0x7196371dde7bb130ull, rows 0xdb83075a5690e996ull -> 0xbdf7be966e72b156ull, final_hash 0x23acbc0041308125ull -> 0x92f95865ffb213eeull [H-THIN]
//   Random03/1/0: boundary 0x36230659e7bf570eull -> 0x7196371dde7bb130ull, final_hash 0x23acbc0041308125ull -> 0x92f95865ffb213eeull [H-THIN]
//   Random04/0/1: boundary 0x0c41be29e4497a7cull -> 0x9d74676f534d8b76ull, rows 0x1fdaabb2a1c312cdull -> 0xdb1c5eb0cb9f6c32ull, final_hash 0x542f1b01ef32d535ull -> 0x82a419ac37909af3ull [H-THIN]
//   Random04/0/0: boundary 0x0c41be29e4497a7cull -> 0x9d74676f534d8b76ull, final_hash 0x542f1b01ef32d535ull -> 0x82a419ac37909af3ull [H-THIN]
//   Random04/1/1: boundary 0x93ade030662e0b77ull -> 0x19cdc09e2267df5aull, rows 0x5beecc5dc910feb8ull -> 0x7eca887896ce161bull, final_hash 0x254f4f4933be69e0ull -> 0x350e10b2e19f0b44ull [H-THIN]
//   Random04/1/0: boundary 0x93ade030662e0b77ull -> 0x19cdc09e2267df5aull, final_hash 0x254f4f4933be69e0ull -> 0x350e10b2e19f0b44ull [H-THIN]
//   Random05/0/1: boundary 0x3e8e6495fe2e6dc1ull -> 0xac397a37be0d4789ull, rows 0x2703dbc59d3516a6ull -> 0x64b7bb57706476b6ull, final_hash 0xb72557b7f6894eafull -> 0x85274de8bea42d05ull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random05/0/0: boundary 0x3e8e6495fe2e6dc1ull -> 0xac397a37be0d4789ull, final_hash 0xb72557b7f6894eafull -> 0x85274de8bea42d05ull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random05/1/1: boundary 0x4be132773d14c0e0ull -> 0xbd96a4fdd0383edbull, rows 0xa6803dead66d3343ull -> 0xdcb784e78fba749eull, final_hash 0xb3561169b361d8bfull -> 0x919116731d265d3dull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random05/1/0: boundary 0x4be132773d14c0e0ull -> 0xbd96a4fdd0383edbull, final_hash 0xb3561169b361d8bfull -> 0x919116731d265d3dull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random06/0/1: boundary 0xecb44da2cbdb5c42ull -> 0x7deef79bd0217f64ull, rows 0x5485171eedfc86cfull -> 0xd166805cc595f38eull, final_hash 0xff2efe1925e45a9dull -> 0x4c7c821f90e38cccull [H-THIN, PAR-CASHFEE]
//   Random06/0/0: boundary 0xecb44da2cbdb5c42ull -> 0x7deef79bd0217f64ull, final_hash 0xff2efe1925e45a9dull -> 0x4c7c821f90e38cccull [H-THIN, PAR-CASHFEE]
//   Random06/1/1: boundary 0x65cc03efd59ec6b5ull -> 0x8a1bb21a5e64fed9ull, rows 0x2dce2153546130dbull -> 0x7d881d1a93512848ull, final_hash 0x1130940f86f108d2ull -> 0xaa8716ffbdfd11b2ull [H-THIN, PAR-CASHFEE]
//   Random06/1/0: boundary 0x65cc03efd59ec6b5ull -> 0x8a1bb21a5e64fed9ull, final_hash 0x1130940f86f108d2ull -> 0xaa8716ffbdfd11b2ull [H-THIN, PAR-CASHFEE]
//   Random07/0/1: boundary 0x7bf47df91573ab9cull -> 0xe6120913fe5da50dull, rows 0x3c1feb47a4d6d81eull -> 0xe90b62d77e4625b7ull, final_hash 0x438a828933e58c5bull -> 0xbc6f67df5b0f0b2full [H-THIN]
//   Random07/0/0: boundary 0x7bf47df91573ab9cull -> 0xe6120913fe5da50dull, final_hash 0x438a828933e58c5bull -> 0xbc6f67df5b0f0b2full [H-THIN]
//   Random07/1/1: boundary 0x29fcc776be13bdf5ull -> 0xe2c3492a3155bf7dull, rows 0x9a5ab1b2b00efff1ull -> 0x0e5f1aa6cabc3a32ull, final_hash 0x353c5f0e5bc1c22bull -> 0xbad1ae57e202b2d0ull [H-THIN]
//   Random07/1/0: boundary 0x29fcc776be13bdf5ull -> 0xe2c3492a3155bf7dull, final_hash 0x353c5f0e5bc1c22bull -> 0xbad1ae57e202b2d0ull [H-THIN]
//   Random08/0/1: boundary 0xc2f66d9e5f4943c7ull -> 0x0a3af182d33c479aull, rows 0xf4a38750150093e6ull -> 0xc91b237d10b90ecbull, final_hash 0x9ce7eb6ee2b122baull -> 0x1930dc38f4f605fbull [PAR-ORDERS-2, H-THIN]
//   Random08/0/0: boundary 0xc2f66d9e5f4943c7ull -> 0x0a3af182d33c479aull, final_hash 0x9ce7eb6ee2b122baull -> 0x1930dc38f4f605fbull [PAR-ORDERS-2, H-THIN]
//   Random08/1/1: boundary 0xbc7e1d017519ee12ull -> 0xc981400f75b65614ull, rows 0xc18ef29ec0f4fa8eull -> 0xb37d8f41ed349758ull, final_hash 0xbd83191789f76873ull -> 0xe48afc5e8a67e872ull [PAR-ORDERS-2, H-THIN]
//   Random08/1/0: boundary 0xbc7e1d017519ee12ull -> 0xc981400f75b65614ull, final_hash 0xbd83191789f76873ull -> 0xe48afc5e8a67e872ull [PAR-ORDERS-2, H-THIN]
//   Random09/0/1: boundary 0x400c46d70e6e84bcull -> 0xaaff8dcd840f16ceull, rows 0xc58cc1d4b5bd3580ull -> 0x9021538022cf9b9bull, final_hash 0x1f6cdd2e111e016aull -> 0xbbe3c07366b0cbeaull [H-THIN]
//   Random09/0/0: boundary 0x400c46d70e6e84bcull -> 0xaaff8dcd840f16ceull, final_hash 0x1f6cdd2e111e016aull -> 0xbbe3c07366b0cbeaull [H-THIN]
//   Random09/1/1: boundary 0x32d4b35f029bad56ull -> 0x026e829145cad6f5ull, rows 0x447742874dde46e0ull -> 0x32ca6bae685cea43ull, final_hash 0x3d99e7abdd92a773ull -> 0xc55c597c6508d557ull [H-THIN]
//   Random09/1/0: boundary 0x32d4b35f029bad56ull -> 0x026e829145cad6f5ull, final_hash 0x3d99e7abdd92a773ull -> 0xc55c597c6508d557ull [H-THIN]
//   Random10/0/1: boundary 0x998ee74ea73334c6ull -> 0x82933908492fe6aeull, rows 0x5a3104007433abc0ull -> 0x839a10fa6478c692ull, final_hash 0x0a7888fb9b890fb4ull -> 0x6907e89e2f502bd7ull [PAR-ORDERS-2, H-THIN]
//   Random10/0/0: boundary 0x998ee74ea73334c6ull -> 0x82933908492fe6aeull, final_hash 0x0a7888fb9b890fb4ull -> 0x6907e89e2f502bd7ull [PAR-ORDERS-2, H-THIN]
//   Random10/1/1: boundary 0xde7dbd52ac33a7ffull -> 0x3af283057bf553afull, rows 0xaf8f0ca763b06949ull -> 0xd948d5022e691361ull, final_hash 0xfbe70c357ac296cfull -> 0x794b361143554e09ull [PAR-ORDERS-2, H-THIN]
//   Random10/1/0: boundary 0xde7dbd52ac33a7ffull -> 0x3af283057bf553afull, final_hash 0xfbe70c357ac296cfull -> 0x794b361143554e09ull [PAR-ORDERS-2, H-THIN]
//   Random11/0/1: boundary 0x805038d1cb0a3848ull -> 0x9f99f3ad7d35ba23ull, rows 0xebc3fde6db4a37f3ull -> 0x29a35fd6705cc48aull, final_hash 0x27bc15c5c142c728ull -> 0x8235cad2a6dfb3f3ull [H-THIN]
//   Random11/0/0: boundary 0x805038d1cb0a3848ull -> 0x9f99f3ad7d35ba23ull, final_hash 0x27bc15c5c142c728ull -> 0x8235cad2a6dfb3f3ull [H-THIN]
//   Random11/1/1: boundary 0x4a739854a58a3db9ull -> 0xf6fb4588ed987e13ull, rows 0xc91f1e4519586a06ull -> 0x7dcd8b5314fb7562ull, final_hash 0x8af717fd3fa04097ull -> 0xb44ac10707d01de6ull [H-THIN]
//   Random11/1/0: boundary 0x4a739854a58a3db9ull -> 0xf6fb4588ed987e13ull, final_hash 0x8af717fd3fa04097ull -> 0xb44ac10707d01de6ull [H-THIN]
//   Random12/0/1: boundary 0xb9a9bb3fafab7349ull -> 0xc02247ff66b0dc87ull, rows 0xe93fb7b821f6a7feull -> 0xf39477bfa32bb689ull, final_hash 0x29c94b5df165789aull -> 0x5f0b7200f4ecdfe1ull [PAR-ORDERS-2, H-THIN]
//   Random12/0/0: boundary 0xb9a9bb3fafab7349ull -> 0xc02247ff66b0dc87ull, final_hash 0x29c94b5df165789aull -> 0x5f0b7200f4ecdfe1ull [PAR-ORDERS-2, H-THIN]
//   Random12/1/1: boundary 0x298ab491e3caa61full -> 0xfcd62d0327e0553aull, rows 0xf8e78400f1c148acull -> 0xf36949e9fad408efull, final_hash 0x927c4394206b42b2ull -> 0x84a69af72aae96d9ull [PAR-ORDERS-2, H-THIN]
//   Random12/1/0: boundary 0x298ab491e3caa61full -> 0xfcd62d0327e0553aull, final_hash 0x927c4394206b42b2ull -> 0x84a69af72aae96d9ull [PAR-ORDERS-2, H-THIN]
//   Random13/0/1: boundary 0x39caae56088c1db8ull -> 0x53be6a77e760fe0bull, rows 0x4028b545fb2c3ad9ull -> 0xe1b3dac90adb9f4bull, final_hash 0xc19e5f5bbefe0e7full -> 0xafd98319ef581f61ull [H-THIN]
//   Random13/0/0: boundary 0x39caae56088c1db8ull -> 0x53be6a77e760fe0bull, final_hash 0xc19e5f5bbefe0e7full -> 0xafd98319ef581f61ull [H-THIN]
//   Random13/1/1: boundary 0x07b714c492b5ae85ull -> 0xd238668589210027ull, rows 0xa03b3f8bed95186dull -> 0xc4b7dac2b95e01fbull, final_hash 0xa9f1d1a463925b52ull -> 0xb4b9d6f51a69342full [H-THIN]
//   Random13/1/0: boundary 0x07b714c492b5ae85ull -> 0xd238668589210027ull, final_hash 0xa9f1d1a463925b52ull -> 0xb4b9d6f51a69342full [H-THIN]
//   Random14/0/1: boundary 0x21085d70db4c336bull -> 0xd37abe66ab158e44ull, rows 0x394ebfbc2c15522aull -> 0x38cb950f5ceb9d9cull, final_hash 0xad1f71b1afdd37f8ull -> 0x9d488869e9756d89ull [H-THIN]
//   Random14/0/0: boundary 0x21085d70db4c336bull -> 0xd37abe66ab158e44ull, final_hash 0xad1f71b1afdd37f8ull -> 0x9d488869e9756d89ull [H-THIN]
//   Random14/1/1: boundary 0x5a8dbff598244e8cull -> 0xb8392469a2a0abfeull, rows 0x4c48857b5cd25816ull -> 0xfed8161637d6c938ull, final_hash 0x7f45221fb1111aa3ull -> 0x04b4096b966c585cull [H-THIN]
//   Random14/1/0: boundary 0x5a8dbff598244e8cull -> 0xb8392469a2a0abfeull, final_hash 0x7f45221fb1111aa3ull -> 0x04b4096b966c585cull [H-THIN]
//   Random15/0/1: boundary 0x1fe125a3fb2912dfull -> 0x1fc67d9462b82276ull, rows 0x9ef69d4200bfb809ull -> 0x167381a97aa1c870ull, final_hash 0xf8da94854e79d89eull -> 0x69f92f0d300a126eull [H-THIN]
//   Random15/0/0: boundary 0x1fe125a3fb2912dfull -> 0x1fc67d9462b82276ull, final_hash 0xf8da94854e79d89eull -> 0x69f92f0d300a126eull [H-THIN]
//   Random15/1/1: boundary 0x7b17bf5a43044023ull -> 0xbbbd08da5449bc19ull, rows 0xdeec1e0290d1370dull -> 0x2a9a6d807f0676baull, final_hash 0x01758143c50ac69dull -> 0xe8dd6d8df584c6d6ull [H-THIN]
//   Random15/1/0: boundary 0x7b17bf5a43044023ull -> 0xbbbd08da5449bc19ull, final_hash 0x01758143c50ac69dull -> 0xe8dd6d8df584c6d6ull [H-THIN]
//   Random16/0/1: boundary 0xde7f3e61caa50135ull -> 0xe8851a2e0e645003ull, rows 0x9593cb63a9a06f14ull -> 0xcfab7fb0e8c24b17ull, final_hash 0xc99a0f083d0b2507ull -> 0x5639dcc11e103f25ull [H-THIN]
//   Random16/0/0: boundary 0xde7f3e61caa50135ull -> 0xe8851a2e0e645003ull, final_hash 0xc99a0f083d0b2507ull -> 0x5639dcc11e103f25ull [H-THIN]
//   Random16/1/1: boundary 0xffbc34c7947c611bull -> 0x431440275998e000ull, rows 0xa2b9ee52a1338391ull -> 0x90d12ea4ed48dd05ull, final_hash 0x1f80513beefa0b1aull -> 0xf7e82ef73f56a2eeull [H-THIN]
//   Random16/1/0: boundary 0xffbc34c7947c611bull -> 0x431440275998e000ull, final_hash 0x1f80513beefa0b1aull -> 0xf7e82ef73f56a2eeull [H-THIN]
//   Random17/0/1: boundary 0x15bab2d913fb1d81ull -> 0xf4b303a1ef4696f7ull, rows 0x0a3d587bbe912dcfull -> 0x6417861b10d32340ull, final_hash 0x7185bfaebb406df5ull -> 0xa61332be53034674ull [PAR-ORDERS-2, H-THIN]
//   Random17/0/0: boundary 0x15bab2d913fb1d81ull -> 0xf4b303a1ef4696f7ull, final_hash 0x7185bfaebb406df5ull -> 0xa61332be53034674ull [PAR-ORDERS-2, H-THIN]
//   Random17/1/1: boundary 0xa978788efbcc1631ull -> 0x4fbe2d70efbe24eaull, rows 0xbcbe24594a8acfcaull -> 0xaf770da711891f5aull, final_hash 0x285eaf39ec559587ull -> 0x6665febf6fb7f354ull [PAR-ORDERS-2, H-THIN]
//   Random17/1/0: boundary 0xa978788efbcc1631ull -> 0x4fbe2d70efbe24eaull, final_hash 0x285eaf39ec559587ull -> 0x6665febf6fb7f354ull [PAR-ORDERS-2, H-THIN]
//   Random18/0/1: boundary 0x90ed08a2949b1fb6ull -> 0xf434360cb53f77baull, rows 0x665cda1c725bc1b2ull -> 0xff5d4060a3fafb03ull, final_hash 0xe16bbfbfa58dbeb1ull -> 0xe0f82ba48054cc9cull [PAR-ORDERS-2, H-THIN]
//   Random18/0/0: boundary 0x90ed08a2949b1fb6ull -> 0xf434360cb53f77baull, final_hash 0xe16bbfbfa58dbeb1ull -> 0xe0f82ba48054cc9cull [PAR-ORDERS-2, H-THIN]
//   Random18/1/1: boundary 0xbf864c04890cf915ull -> 0x7b6ad000002b1959ull, rows 0x807a82ee057fbb5dull -> 0x70472dcb4abe021full, final_hash 0x5c359872c6618dd3ull -> 0x73a5afc061a888aaull [PAR-ORDERS-2, H-THIN]
//   Random18/1/0: boundary 0xbf864c04890cf915ull -> 0x7b6ad000002b1959ull, final_hash 0x5c359872c6618dd3ull -> 0x73a5afc061a888aaull [PAR-ORDERS-2, H-THIN]
//   Random19/0/1: boundary 0x3c5cc975f928b775ull -> 0xa21f7b0b62d72170ull, rows 0xea691a951590ece8ull -> 0xda14d42130450ee8ull, final_hash 0x17d53da80c3a895full -> 0x0bcf8b1fde6775f8ull [H-THIN]
//   Random19/0/0: boundary 0x3c5cc975f928b775ull -> 0xa21f7b0b62d72170ull, final_hash 0x17d53da80c3a895full -> 0x0bcf8b1fde6775f8ull [H-THIN]
//   Random19/1/1: boundary 0x92536ad17b9fbf26ull -> 0xceae18544190aae2ull, rows 0xabc10759f5e1ffa1ull -> 0x7d8104e455ec01f8ull, final_hash 0x168791086f51c368ull -> 0x426c72d5bce82609ull [H-THIN]
//   Random19/1/0: boundary 0x92536ad17b9fbf26ull -> 0xceae18544190aae2ull, final_hash 0x168791086f51c368ull -> 0x426c72d5bce82609ull [H-THIN]
//   Random20/0/1: boundary 0x90b20d166e1357e0ull -> 0xad83f25bfdab1b50ull, rows 0x808745030887aa13ull -> 0x103b25042e1313deull, final_hash 0x3968c24c22199036ull -> 0xb27d00f43fad75a1ull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random20/0/0: boundary 0x90b20d166e1357e0ull -> 0xad83f25bfdab1b50ull, final_hash 0x3968c24c22199036ull -> 0xb27d00f43fad75a1ull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random20/1/1: boundary 0xa82d4e53d2192a5full -> 0x4b8bcf5ef1f015c5ull, rows 0x8e1411c055e37af3ull -> 0x6e2d790aa8a7762bull, final_hash 0x5c29f15f02417fcaull -> 0xd3e60d6fda04adbeull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random20/1/0: boundary 0xa82d4e53d2192a5full -> 0x4b8bcf5ef1f015c5ull, final_hash 0x5c29f15f02417fcaull -> 0xd3e60d6fda04adbeull [PAR-ORDERS-2, H-THIN, PAR-CASHFEE]
//   Random21/0/1: boundary 0x18e96beb584671fcull -> 0xd7b52779988b5cfaull, rows 0x6c5b4e5a67209f94ull -> 0xcfddcd52fb629169ull, final_hash 0xca719be0f46f42acull -> 0xfd9b7e4dad3197b5ull [H-THIN]
//   Random21/0/0: boundary 0x18e96beb584671fcull -> 0xd7b52779988b5cfaull, final_hash 0xca719be0f46f42acull -> 0xfd9b7e4dad3197b5ull [H-THIN]
//   Random21/1/1: boundary 0xd32a038cc5b6ea6eull -> 0x1c515b9e6cd109a3ull, rows 0x9074957bf890f8e6ull -> 0xaa94d0f54845ee02ull, final_hash 0xb6387745e72b0075ull -> 0x29fa4e20de356d85ull [H-THIN]
//   Random21/1/0: boundary 0xd32a038cc5b6ea6eull -> 0x1c515b9e6cd109a3ull, final_hash 0xb6387745e72b0075ull -> 0x29fa4e20de356d85ull [H-THIN]
//   Random22/0/1: boundary 0xef05a2f01ca0c05cull -> 0x79adc16250cf8292ull, rows 0xb151ebfe9a44ebebull -> 0x2512a0afd913906aull, final_hash 0x1b1b4c42bccc2191ull -> 0x1d49ae94182c6dc3ull [PAR-ORDERS-2, H-THIN]
//   Random22/0/0: boundary 0xef05a2f01ca0c05cull -> 0x79adc16250cf8292ull, final_hash 0x1b1b4c42bccc2191ull -> 0x1d49ae94182c6dc3ull [PAR-ORDERS-2, H-THIN]
//   Random22/1/1: boundary 0x1624d3651edc9089ull -> 0x301434ca9762fba0ull, rows 0x2a2f5457686fdb7full -> 0x9371e473c135020full, final_hash 0xb361721c9b7f57e7ull -> 0xaadd4e3cb0a37251ull [PAR-ORDERS-2, H-THIN]
//   Random22/1/0: boundary 0x1624d3651edc9089ull -> 0x301434ca9762fba0ull, final_hash 0xb361721c9b7f57e7ull -> 0xaadd4e3cb0a37251ull [PAR-ORDERS-2, H-THIN]
//   Random23/0/1: boundary 0xc50cf90af093d6e9ull -> 0xbf93319ca8e8ed61ull, rows 0x629f1e11fd65d1cdull -> 0x178099cac4dd9abfull, final_hash 0x9f14134203a5c6e9ull -> 0x160121fb8a6ad628ull [PAR-ORDERS-2, H-THIN]
//   Random23/0/0: boundary 0xc50cf90af093d6e9ull -> 0xbf93319ca8e8ed61ull, final_hash 0x9f14134203a5c6e9ull -> 0x160121fb8a6ad628ull [PAR-ORDERS-2, H-THIN]
//   Random23/1/1: boundary 0x61be7e60a493c3efull -> 0x03336650fccfc186ull, rows 0x7182d347041d20e2ull -> 0x84fb2988132b6bdbull, final_hash 0xcac3f08a3f6d7067ull -> 0x54a3c7db6bc08316ull [PAR-ORDERS-2, H-THIN]
//   Random23/1/0: boundary 0x61be7e60a493c3efull -> 0x03336650fccfc186ull, final_hash 0xcac3f08a3f6d7067ull -> 0x54a3c7db6bc08316ull [PAR-ORDERS-2, H-THIN]
//   Random24/0/1: boundary 0xadbbd26ef9c19430ull -> 0x21714f0414285779ull, rows 0x7cea484a04d1bc6dull -> 0x8e07ee97e3c18592ull, final_hash 0x880c60f0ef5d5a7dull -> 0x9b4982cc0c9d5836ull [H-THIN]
//   Random24/0/0: boundary 0xadbbd26ef9c19430ull -> 0x21714f0414285779ull, final_hash 0x880c60f0ef5d5a7dull -> 0x9b4982cc0c9d5836ull [H-THIN]
//   Random24/1/1: boundary 0x91d34f247834f4e9ull -> 0x104927385caf1bafull, rows 0xf9fa951efcc4b1caull -> 0xb58d2d29b9934e0cull, final_hash 0xc06e2e1df8db5231ull -> 0x892eef5960b6186eull [H-THIN]
//   Random24/1/0: boundary 0x91d34f247834f4e9ull -> 0x104927385caf1bafull, final_hash 0xc06e2e1df8db5231ull -> 0x892eef5960b6186eull [H-THIN]
//   Random25/0/1: boundary 0x1091baf336b7e96aull -> 0x7fe75851d29b5f6aull, rows 0x5836120ce0f3d783ull -> 0xbd64625a7bcfb73cull, final_hash 0x3f0d68bfc74cf35full -> 0xdbdc12e31962344aull [H-THIN]
//   Random25/0/0: boundary 0x1091baf336b7e96aull -> 0x7fe75851d29b5f6aull, final_hash 0x3f0d68bfc74cf35full -> 0xdbdc12e31962344aull [H-THIN]
//   Random25/1/1: boundary 0x4c59eab8929878abull -> 0x49f7049727341b3cull, rows 0x90bf03c0ed26cd99ull -> 0x4023f4c7efa8cdacull, final_hash 0xeb9d9c36364972dfull -> 0x1e3a08e1516ae4beull [H-THIN]
//   Random25/1/0: boundary 0x4c59eab8929878abull -> 0x49f7049727341b3cull, final_hash 0xeb9d9c36364972dfull -> 0x1e3a08e1516ae4beull [H-THIN]
//   Random26/0/1: boundary 0x406a1ebe98ed8ee5ull -> 0xca8049a8b96e9724ull, rows 0xc4ceaa2f46b3b1c7ull -> 0xc7e39193f4b07aa7ull, final_hash 0x6d9f1512cb3c63efull -> 0xf4e31e8175400963ull [H-THIN]
//   Random26/0/0: boundary 0x406a1ebe98ed8ee5ull -> 0xca8049a8b96e9724ull, final_hash 0x6d9f1512cb3c63efull -> 0xf4e31e8175400963ull [H-THIN]
//   Random26/1/1: boundary 0x28ce140c5a29687dull -> 0x9c9ac48945130531ull, rows 0x383f34833e879b1bull -> 0xeb4d985eb31f93e0ull, final_hash 0x500ef2279c277ba0ull -> 0xecd913dc1c2bb6edull [H-THIN]
//   Random26/1/0: boundary 0x28ce140c5a29687dull -> 0x9c9ac48945130531ull, final_hash 0x500ef2279c277ba0ull -> 0xecd913dc1c2bb6edull [H-THIN]
//   Random27/0/1: boundary 0xeafcaf72c5794d88ull -> 0xa5ad84fe83acddfcull, rows 0xfbb77c6f11f0944full -> 0x4da695a0a63ae358ull, final_hash 0xf2d844781c8e9819ull -> 0x70f7b127c522e392ull [H-THIN]
//   Random27/0/0: boundary 0xeafcaf72c5794d88ull -> 0xa5ad84fe83acddfcull, final_hash 0xf2d844781c8e9819ull -> 0x70f7b127c522e392ull [H-THIN]
//   Random27/1/1: boundary 0x433fe5d0340138d8ull -> 0x67f5b41cf936747aull, rows 0x80e409be19d6131dull -> 0x06665f5393126836ull, final_hash 0x2a459b69d95400b1ull -> 0x94de1904cefde26dull [H-THIN]
//   Random27/1/0: boundary 0x433fe5d0340138d8ull -> 0x67f5b41cf936747aull, final_hash 0x2a459b69d95400b1ull -> 0x94de1904cefde26dull [H-THIN]
//   Random28/0/1: boundary 0xa0bb8c1925814fe3ull -> 0x8b9cc3d4febe4c62ull, rows 0x8e8763454e7d2dcaull -> 0x69471bc0f4097ac1ull, final_hash 0xe51c2406011cd87dull -> 0x373d1983261f87caull [H-THIN]
//   Random28/0/0: boundary 0xa0bb8c1925814fe3ull -> 0x8b9cc3d4febe4c62ull, final_hash 0xe51c2406011cd87dull -> 0x373d1983261f87caull [H-THIN]
//   Random28/1/1: boundary 0xdb2802eb6d8819c7ull -> 0x57f3120e39e241ddull, rows 0x910e834a102ac932ull -> 0x0a99bf96869493a4ull, final_hash 0x7406a539e21e57ceull -> 0xe2efc2ce4ee88ff9ull [H-THIN]
//   Random28/1/0: boundary 0xdb2802eb6d8819c7ull -> 0x57f3120e39e241ddull, final_hash 0x7406a539e21e57ceull -> 0xe2efc2ce4ee88ff9ull [H-THIN]
//   Random29/0/1: boundary 0x2bbdb428b4a78935ull -> 0x89b631d5f5f01691ull, rows 0x6c7b12c7d5aa45e4ull -> 0x167525b5e459f6a9ull, final_hash 0xfd3d2fb6be6132d7ull -> 0xb42cb126538c6f0aull [H-THIN]
//   Random29/0/0: boundary 0x2bbdb428b4a78935ull -> 0x89b631d5f5f01691ull, final_hash 0xfd3d2fb6be6132d7ull -> 0xb42cb126538c6f0aull [H-THIN]
//   Random29/1/1: boundary 0x2bc2551fd2128e20ull -> 0x41cca15aeaf4b30dull, rows 0xb9728dfab890bfd1ull -> 0x5c0fe05b50ac7989ull, final_hash 0x082924a3760602daull -> 0xdaa6c53d3410e42full [H-THIN]
//   Random29/1/0: boundary 0x2bc2551fd2128e20ull -> 0x41cca15aeaf4b30dull, final_hash 0x082924a3760602daull -> 0xdaa6c53d3410e42full [H-THIN]
//   Random30/0/1: boundary 0x585a1a9f34476a29ull -> 0xe74142e41965c7f8ull, rows 0x5d09652b7dc7603full -> 0x7d6bfad3ec602d1eull, final_hash 0x8e3b3ec00a1454a2ull -> 0x2ff813254130dde5ull [H-THIN]
//   Random30/0/0: boundary 0x585a1a9f34476a29ull -> 0xe74142e41965c7f8ull, final_hash 0x8e3b3ec00a1454a2ull -> 0x2ff813254130dde5ull [H-THIN]
//   Random30/1/1: boundary 0x8de0587cbe97fc0aull -> 0xffbc3c35359e842dull, rows 0x2fc1ebe82b1783eeull -> 0xa978037a0a737ed4ull, final_hash 0x7ffde30dc93fc9d7ull -> 0xb713984b2b953de4ull [H-THIN]
//   Random30/1/0: boundary 0x8de0587cbe97fc0aull -> 0xffbc3c35359e842dull, final_hash 0x7ffde30dc93fc9d7ull -> 0xb713984b2b953de4ull [H-THIN]
//   Random31/0/1: boundary 0x09b545a0067e8c26ull -> 0xc1d0985632aa85e5ull, rows 0x3c6ae0150bb63629ull -> 0xb1ff4f1ff8ce7ff6ull, final_hash 0xfaf6a143c8b0d038ull -> 0x0138efa3affc4452ull [H-THIN]
//   Random31/0/0: boundary 0x09b545a0067e8c26ull -> 0xc1d0985632aa85e5ull, final_hash 0xfaf6a143c8b0d038ull -> 0x0138efa3affc4452ull [H-THIN]
//   Random31/1/1: boundary 0xb42bd9cfbe060a73ull -> 0x29c04e4a3f62fc66ull, rows 0x928f7cfde5bdb105ull -> 0xd37bee2bcbd5b472ull, final_hash 0xf602f077ecb2b7cfull -> 0x3e283f49a532b649ull [H-THIN]
//   Random31/1/0: boundary 0xb42bd9cfbe060a73ull -> 0x29c04e4a3f62fc66ull, final_hash 0xf602f077ecb2b7cfull -> 0x3e283f49a532b649ull [H-THIN]
//   Random32/0/1: boundary 0x220cd02053dbc40aull -> 0x69fb37996a1a6d8aull, rows 0x9afe2ada13350695ull -> 0x4eda1ad97257444eull, final_hash 0xe577534dd3033b52ull -> 0xf8f4a46581375bc8ull [H-THIN]
//   Random32/0/0: boundary 0x220cd02053dbc40aull -> 0x69fb37996a1a6d8aull, final_hash 0xe577534dd3033b52ull -> 0xf8f4a46581375bc8ull [H-THIN]
//   Random32/1/1: boundary 0xc0ca43094334f008ull -> 0x6aa8d3b227f15c4cull, rows 0xe85eb4136b8c435dull -> 0xefb2e786712329f2ull, final_hash 0xba233c9fc46444a4ull -> 0xe3b7a40e1641948dull [H-THIN]
//   Random32/1/0: boundary 0xc0ca43094334f008ull -> 0x6aa8d3b227f15c4cull, final_hash 0xba233c9fc46444a4ull -> 0xe3b7a40e1641948dull [H-THIN]
//   Random33/0/1: boundary 0xbfcfebe96632bd39ull -> 0x9651f8f876e48213ull, rows 0x116bc2f57887ba4bull -> 0x70cd8d3b24d08640ull, final_hash 0xf8a0e855a842d39cull -> 0x495394a49a7d3245ull [H-THIN]
//   Random33/0/0: boundary 0xbfcfebe96632bd39ull -> 0x9651f8f876e48213ull, final_hash 0xf8a0e855a842d39cull -> 0x495394a49a7d3245ull [H-THIN]
//   Random33/1/1: boundary 0xe17f0353f37c41f1ull -> 0x23686cd9a3fe0637ull, rows 0x0ba98d74e8b769b7ull -> 0x17ecf363cd313d8aull, final_hash 0xb76d3ca699ea4ebdull -> 0xcefd187486fda5beull [H-THIN]
//   Random33/1/0: boundary 0xe17f0353f37c41f1ull -> 0x23686cd9a3fe0637ull, final_hash 0xb76d3ca699ea4ebdull -> 0xcefd187486fda5beull [H-THIN]
//   Random34/0/1: boundary 0xea1b68237d95805full -> 0xb0d26d6ec62ee0b2ull, rows 0xb29d9ea005d9c282ull -> 0xe24b790bed6d8209ull, final_hash 0xb03d41aea9c00c63ull -> 0xa8799fc8644a8be8ull [H-THIN]
//   Random34/0/0: boundary 0xea1b68237d95805full -> 0xb0d26d6ec62ee0b2ull, final_hash 0xb03d41aea9c00c63ull -> 0xa8799fc8644a8be8ull [H-THIN]
//   Random34/1/1: boundary 0x4ecacf8ab2d85c47ull -> 0x40ad548ed9e2d639ull, rows 0x294fe821fef3729dull -> 0x2d022bb216743a64ull, final_hash 0xe4e38b6ada294505ull -> 0x0a4527b569ac8a10ull [H-THIN]
//   Random34/1/0: boundary 0x4ecacf8ab2d85c47ull -> 0x40ad548ed9e2d639ull, final_hash 0xe4e38b6ada294505ull -> 0x0a4527b569ac8a10ull [H-THIN]
//   Random35/0/1: boundary 0xeb16fb1a6bc80c17ull -> 0xbdcab3fd94434657ull, rows 0x7265444996669f20ull -> 0x8f07aebde3f01772ull, final_hash 0xb971c6bc6d7ac182ull -> 0x4d118037ee1626adull [H-THIN, PAR-CASHFEE]
//   Random35/0/0: boundary 0xeb16fb1a6bc80c17ull -> 0xbdcab3fd94434657ull, final_hash 0xb971c6bc6d7ac182ull -> 0x4d118037ee1626adull [H-THIN, PAR-CASHFEE]
//   Random35/1/1: boundary 0x193ec2cb9a163900ull -> 0x9f158f1f03765f97ull, rows 0x9233c78214742aa3ull -> 0x7ea6860a76f2a755ull, final_hash 0xa9bdcf22e28567b2ull -> 0x07820fe3390f4450ull [H-THIN, PAR-CASHFEE]
//   Random35/1/0: boundary 0x193ec2cb9a163900ull -> 0x9f158f1f03765f97ull, final_hash 0xa9bdcf22e28567b2ull -> 0x07820fe3390f4450ull [H-THIN, PAR-CASHFEE]
//   Random36/0/1: boundary 0xd4b5588948d4b755ull -> 0xc06367cbde7ecc9aull, rows 0x6af2dc7dd208ef5dull -> 0x9c13280fd6c4a76full, final_hash 0x1980e25b047dea78ull -> 0x4a73a58e1bf4c419ull [PAR-ORDERS-2, H-THIN]
//   Random36/0/0: boundary 0xd4b5588948d4b755ull -> 0xc06367cbde7ecc9aull, final_hash 0x1980e25b047dea78ull -> 0x4a73a58e1bf4c419ull [PAR-ORDERS-2, H-THIN]
//   Random36/1/1: boundary 0xd1532dd9d52ae5f4ull -> 0xf78394d86184426aull, rows 0x0e1d68d8d6c4c5e2ull -> 0xd52d837b120d0443ull, final_hash 0xe93d9e6c724efef6ull -> 0x1e90f705be3da39full [PAR-ORDERS-2, H-THIN]
//   Random36/1/0: boundary 0xd1532dd9d52ae5f4ull -> 0xf78394d86184426aull, final_hash 0xe93d9e6c724efef6ull -> 0x1e90f705be3da39full [PAR-ORDERS-2, H-THIN]
//   Random37/0/1: boundary 0x3a89ff92c403a3e7ull -> 0x8af4f686e8afd249ull, rows 0xddda8d77310d918full -> 0xb43a05dbbc636b7aull, final_hash 0xff9c74898bf3a72aull -> 0x8692adfc1cddb1c4ull [PAR-ORDERS-2, H-THIN]
//   Random37/0/0: boundary 0x3a89ff92c403a3e7ull -> 0x8af4f686e8afd249ull, final_hash 0xff9c74898bf3a72aull -> 0x8692adfc1cddb1c4ull [PAR-ORDERS-2, H-THIN]
//   Random37/1/1: boundary 0x8a36a09ee42999ecull -> 0xe82a3b0bd1861474ull, rows 0xf12dd4800e96f492ull -> 0x5ea014024a78fb97ull, final_hash 0x9f14bee9808ee8baull -> 0x1ace37e580b56141ull [PAR-ORDERS-2, H-THIN]
//   Random37/1/0: boundary 0x8a36a09ee42999ecull -> 0xe82a3b0bd1861474ull, final_hash 0x9f14bee9808ee8baull -> 0x1ace37e580b56141ull [PAR-ORDERS-2, H-THIN]
//   Random38/0/1: boundary 0x36ed3eee0da888c2ull -> 0xeaf05ca1aedc03d5ull, rows 0x2bf58dbe1c5bd9acull -> 0x80971876a1156ee8ull, final_hash 0x5b82e26291364fc0ull -> 0x2d7719753c10f4bbull [H-THIN, PAR-CASHFEE]
//   Random38/0/0: boundary 0x36ed3eee0da888c2ull -> 0xeaf05ca1aedc03d5ull, final_hash 0x5b82e26291364fc0ull -> 0x2d7719753c10f4bbull [H-THIN, PAR-CASHFEE]
//   Random38/1/1: boundary 0xa3225feaf19b98feull -> 0x8285a035265d771cull, rows 0x59c34402fcf68e2aull -> 0x0d3b927724077789ull, final_hash 0x135197c1ef34cbbdull -> 0x09336a0556a2fbb7ull [H-THIN, PAR-CASHFEE]
//   Random38/1/0: boundary 0xa3225feaf19b98feull -> 0x8285a035265d771cull, final_hash 0x135197c1ef34cbbdull -> 0x09336a0556a2fbb7ull [H-THIN, PAR-CASHFEE]
//   Random39/0/1: boundary 0x9bcdaebb98702055ull -> 0xc989defa2d8cff00ull, rows 0xf4194fbb3f8e63f4ull -> 0x31db41d49a36aaa6ull, final_hash 0x3026f01eb73dfcdaull -> 0xb8c88da9531702d9ull [H-THIN]
//   Random39/0/0: boundary 0x9bcdaebb98702055ull -> 0xc989defa2d8cff00ull, final_hash 0x3026f01eb73dfcdaull -> 0xb8c88da9531702d9ull [H-THIN]
//   Random39/1/1: boundary 0x5fa98522adc27aafull -> 0x588cc94ab848f7e6ull, rows 0x50b22f98ba965993ull -> 0x3b1478373127afc0ull, final_hash 0x123f0c5b09aeae91ull -> 0xbdab759ad2c5865cull [H-THIN]
//   Random39/1/0: boundary 0x5fa98522adc27aafull -> 0x588cc94ab848f7e6ull, final_hash 0x123f0c5b09aeae91ull -> 0xbdab759ad2c5865cull [H-THIN]
//   Random40/0/1: boundary 0x869959795f89f7afull -> 0xc4f976129a95a285ull, rows 0xe9919376f3542ea7ull -> 0x389162a99c89a49cull, final_hash 0xd91533e6639e22f9ull -> 0xcafbb488b92f9edaull [PAR-ORDERS-2, H-THIN]
//   Random40/0/0: boundary 0x869959795f89f7afull -> 0xc4f976129a95a285ull, final_hash 0xd91533e6639e22f9ull -> 0xcafbb488b92f9edaull [PAR-ORDERS-2, H-THIN]
//   Random40/1/1: boundary 0xf47407130500a9bdull -> 0x1cc6041a6a6fcdcdull, rows 0xda9b4928c023ca07ull -> 0x33a043a5f0e45941ull, final_hash 0x5a8f1ec5a18f3731ull -> 0x798fe8d7596aaa9cull [PAR-ORDERS-2, H-THIN]
//   Random40/1/0: boundary 0xf47407130500a9bdull -> 0x1cc6041a6a6fcdcdull, final_hash 0x5a8f1ec5a18f3731ull -> 0x798fe8d7596aaa9cull [PAR-ORDERS-2, H-THIN]
//   Random41/0/1: boundary 0x6509ace183e7d2cdull -> 0xb4b89e111611f4ceull, rows 0x957c5244d07600b9ull -> 0xea3d6d0c77bc7e76ull, final_hash 0xcc1203a69591b134ull -> 0x980f8a18b3d80a23ull [PAR-ORDERS-2, H-THIN]
//   Random41/0/0: boundary 0x6509ace183e7d2cdull -> 0xb4b89e111611f4ceull, final_hash 0xcc1203a69591b134ull -> 0x980f8a18b3d80a23ull [PAR-ORDERS-2, H-THIN]
//   Random41/1/1: boundary 0xd2d43ab5fdd2ef0bull -> 0xf15d27dad1575f3bull, rows 0xb907bbe1bb2da083ull -> 0x9245b7b247af4cc1ull, final_hash 0xc55d2d003a5bec69ull -> 0xc730d99532f512d8ull [PAR-ORDERS-2, H-THIN]
//   Random41/1/0: boundary 0xd2d43ab5fdd2ef0bull -> 0xf15d27dad1575f3bull, final_hash 0xc55d2d003a5bec69ull -> 0xc730d99532f512d8ull [PAR-ORDERS-2, H-THIN]
//   Random42/0/1: boundary 0xa0ee848263988a3dull -> 0x0da9b26d3847ab1full, rows 0x1f2ad0a937e24f39ull -> 0x9c9329bd9adc3676ull, final_hash 0xb124b9f52e8cf9f2ull -> 0x49a0634035589083ull [H-THIN]
//   Random42/0/0: boundary 0xa0ee848263988a3dull -> 0x0da9b26d3847ab1full, final_hash 0xb124b9f52e8cf9f2ull -> 0x49a0634035589083ull [H-THIN]
//   Random42/1/1: boundary 0x7f6282e75cc72bb0ull -> 0xbd61639c42be9cb3ull, rows 0x23bb6075acaedb2eull -> 0x5d2fe8dd7d35b222ull, final_hash 0xdb2120d5edab4d9full -> 0xa80c78dbeddc4468ull [H-THIN]
//   Random42/1/0: boundary 0x7f6282e75cc72bb0ull -> 0xbd61639c42be9cb3ull, final_hash 0xdb2120d5edab4d9full -> 0xa80c78dbeddc4468ull [H-THIN]
//   Random43/0/1: boundary 0x7fb8967d6d6d24d2ull -> 0xc521512ba92a54c9ull, rows 0x98cae92178fe91ebull -> 0x5993bd8ceee91044ull, final_hash 0xdc29a310e9c7d06bull -> 0x5fbe995d73a8bff0ull [H-THIN]
//   Random43/0/0: boundary 0x7fb8967d6d6d24d2ull -> 0xc521512ba92a54c9ull, final_hash 0xdc29a310e9c7d06bull -> 0x5fbe995d73a8bff0ull [H-THIN]
//   Random43/1/1: boundary 0xffd1c55ce888ef72ull -> 0xa9607e56c7e4b193ull, rows 0x8ac3c2c1053a4819ull -> 0x941becccb8fe75ceull, final_hash 0x45393018e93b32beull -> 0xfdc00d0d1ff0cbfbull [H-THIN]
//   Random43/1/0: boundary 0xffd1c55ce888ef72ull -> 0xa9607e56c7e4b193ull, final_hash 0x45393018e93b32beull -> 0xfdc00d0d1ff0cbfbull [H-THIN]
//   Random44/0/1: boundary 0xdae57d80c4d2a634ull -> 0x971e7c4a38e301ddull, rows 0xf7669a1535370da9ull -> 0x55249f0ae51722feull, final_hash 0xc555f0e88b5eb378ull -> 0x5a13570337a638b5ull [PAR-ORDERS-2, H-THIN]
//   Random44/0/0: boundary 0xdae57d80c4d2a634ull -> 0x971e7c4a38e301ddull, final_hash 0xc555f0e88b5eb378ull -> 0x5a13570337a638b5ull [PAR-ORDERS-2, H-THIN]
//   Random44/1/1: boundary 0x360b704190f157adull -> 0x3ee064c4f943e93aull, rows 0x5b2a75cdabd7235cull -> 0xbc62822019ded427ull, final_hash 0xde36f7f290af13a5ull -> 0xc18096028ba7be64ull [PAR-ORDERS-2, H-THIN]
//   Random44/1/0: boundary 0x360b704190f157adull -> 0x3ee064c4f943e93aull, final_hash 0xde36f7f290af13a5ull -> 0xc18096028ba7be64ull [PAR-ORDERS-2, H-THIN]
//   Random45/0/1: boundary 0xbf351c50f4a44f8full -> 0xa155b80e37d41cf2ull, rows 0xfee900af4573bbc1ull -> 0xbacd32f5d8b94030ull, final_hash 0x7f2867c87c78723eull -> 0x598c179a2d5c735cull [PAR-ORDERS-2, H-THIN]
//   Random45/0/0: boundary 0xbf351c50f4a44f8full -> 0xa155b80e37d41cf2ull, final_hash 0x7f2867c87c78723eull -> 0x598c179a2d5c735cull [PAR-ORDERS-2, H-THIN]
//   Random45/1/1: boundary 0x32a1d85e85b93f0aull -> 0x9644e4dd1f925cdfull, rows 0xebcfcdf78cd848a5ull -> 0x2cc38b54d184cf0aull, final_hash 0x56b0e295081820c0ull -> 0x290739687f68f174ull [PAR-ORDERS-2, H-THIN]
//   Random45/1/0: boundary 0x32a1d85e85b93f0aull -> 0x9644e4dd1f925cdfull, final_hash 0x56b0e295081820c0ull -> 0x290739687f68f174ull [PAR-ORDERS-2, H-THIN]
//   Random46/0/1: boundary 0x3ad713968f2546d9ull -> 0xa74f65268d41a1bbull, rows 0x84dd0930114cd829ull -> 0xfc4e6864d98d62c0ull, final_hash 0x6bb382cfb976e148ull -> 0x7097cd184da8a4dcull [H-THIN, PAR-CASHFEE]
//   Random46/0/0: boundary 0x3ad713968f2546d9ull -> 0xa74f65268d41a1bbull, final_hash 0x6bb382cfb976e148ull -> 0x7097cd184da8a4dcull [H-THIN, PAR-CASHFEE]
//   Random46/1/1: boundary 0x997f2e0ee9786d91ull -> 0xb1406e1f21710782ull, rows 0x1ce86cd2c755bea3ull -> 0xe0b910f752cbc3adull, final_hash 0x556134f8585397c9ull -> 0x2539296694529005ull [H-THIN, PAR-CASHFEE]
//   Random46/1/0: boundary 0x997f2e0ee9786d91ull -> 0xb1406e1f21710782ull, final_hash 0x556134f8585397c9ull -> 0x2539296694529005ull [H-THIN, PAR-CASHFEE]
//   Random47/0/1: boundary 0x8ce025f147bbdb2dull -> 0x214dc1308457a01aull, rows 0x74895c0d69d6b4a8ull -> 0xe293c7196f5c9f95ull, final_hash 0x31ec37588708d5f1ull -> 0x8176d644a621a19eull [H-THIN]
//   Random47/0/0: boundary 0x8ce025f147bbdb2dull -> 0x214dc1308457a01aull, final_hash 0x31ec37588708d5f1ull -> 0x8176d644a621a19eull [H-THIN]
//   Random47/1/1: boundary 0xebf0544eb982483aull -> 0xfe949f5ba003397dull, rows 0xca410d7365dca790ull -> 0xe112a9940c547399ull, final_hash 0xa8aff582382caf48ull -> 0x9ee620e1bf252639ull [H-THIN]
//   Random47/1/0: boundary 0xebf0544eb982483aull -> 0xfe949f5ba003397dull, final_hash 0xa8aff582382caf48ull -> 0x9ee620e1bf252639ull [H-THIN]
//   Random48/0/1: boundary 0xaa6b18e4254e2f68ull -> 0x21c0bf9ae910d3acull, rows 0x2f80186c69547a10ull -> 0xe2d98f0ffb5c1b96ull, final_hash 0xaff43b38e6bc02acull -> 0x1e560afd06471537ull [H-THIN]
//   Random48/0/0: boundary 0xaa6b18e4254e2f68ull -> 0x21c0bf9ae910d3acull, final_hash 0xaff43b38e6bc02acull -> 0x1e560afd06471537ull [H-THIN]
//   Random48/1/1: boundary 0x655a5637ae415d60ull -> 0x4fd90c8ca1025428ull, rows 0x13866e45be14eaeeull -> 0x7706d5e9ebfd9226ull, final_hash 0xa0e205aa768a0bc9ull -> 0xee01efa6d7b40515ull [H-THIN]
//   Random48/1/0: boundary 0x655a5637ae415d60ull -> 0x4fd90c8ca1025428ull, final_hash 0xa0e205aa768a0bc9ull -> 0xee01efa6d7b40515ull [H-THIN]
// Fill recalculation corrections move these runs' trade digests (fill recalculation integration: the behaviour
// half of the lane's hash commit b65cee22, which says why each moves: finding
// 4, bc5f7a21, on the chart path; CalcOnFills keeps every trade and renumbers
// Trade::entry_incarnation). Harvested with PINEFORGE_QUIET_BAR_HARVEST on
// the integrated tree, where the integrated source rules' picks had moved the same runs' trade
// digests, so the digests are this tree's, not the lane's; the boundary counts
// equal the separately corrected tree's. Their hash values move once, in the fill recalculation integration v19 hash correction:
//   CalcOnFills/0/1: trades 0x87698c8f4050ce14 -> 0x6f29557db540e116
//   CalcOnFills/0/0: trades 0x87698c8f4050ce14 -> 0x6f29557db540e116
//   Random10/0/1: trades 0xc9ae66b6356d2649 -> 0xaae6484f97956d07, boundary_count 69 -> 67
//   Random10/0/0: trades 0xc9ae66b6356d2649 -> 0xaae6484f97956d07, boundary_count 69 -> 67
//   Random20/0/1: trades 0x936a146fbbfb7d4b -> 0x4ae8ba38071c5c60, boundary_count 70 -> 69
//   Random20/0/0: trades 0x936a146fbbfb7d4b -> 0x4ae8ba38071c5c60, boundary_count 70 -> 69
// expectation corrected (fill recalculation integration v19 hash correction, 15 values over 6 rows), because the integrated tree's picks move v19 hash values inside the unreleased epoch: fill recalculation corrections' recalculation rules (findings 1-2, an exit placed on a fill at a bar's extreme reads that fill; finding 4, after the matcher's own-level fill on a bar's first extreme the recalculation's orders act from that extreme); old values are the integrated source rules' pins, which every fill recalculation integration commit before the order recalculation correction kept (0631e045 reproduces each), harvested with this TU's own switch on the integrated tree and at every order recalculation commit; this host projects one fixed execution hash, so the continuation does not enter; no trade, trade digest or count moves in this commit (the trade digests and boundary counts the order recalculation correction moves are pinned by its behaviour half above):
//   CalcOnFills/0/1: boundary 0xbd9feba11a355c84ull -> 0x109b8bbd2db3c39cull, rows 0xbd62a54cd2c27075ull -> 0x4990637dd008c142ull, final_hash 0x8e716ca55979f5e4ull -> 0x23caae4465e49b8dull [PAR-ORDERS-3 f4]
//   CalcOnFills/0/0: boundary 0xbd9feba11a355c84ull -> 0x109b8bbd2db3c39cull, final_hash 0x8e716ca55979f5e4ull -> 0x23caae4465e49b8dull [PAR-ORDERS-3 f4]
//   Random10/0/1: boundary 0x82933908492fe6aeull -> 0x53a92b8342582407ull, rows 0x839a10fa6478c692ull -> 0x337fd61947e125a0ull, final_hash 0x6907e89e2f502bd7ull -> 0xfb592dc1ad328c0bull [PAR-ORDERS-3 f4]
//   Random10/0/0: boundary 0x82933908492fe6aeull -> 0x53a92b8342582407ull, final_hash 0x6907e89e2f502bd7ull -> 0xfb592dc1ad328c0bull [PAR-ORDERS-3 f4]
//   Random20/0/1: boundary 0xad83f25bfdab1b50ull -> 0x6d39d123fcb64c3cull, rows 0x103b25042e1313deull -> 0x4350e4a911697ba6ull, final_hash 0xb27d00f43fad75a1ull -> 0x2fff8a1132834fe4ull [PAR-ORDERS-3 f4]
//   Random20/0/0: boundary 0xad83f25bfdab1b50ull -> 0x6d39d123fcb64c3cull, final_hash 0xb27d00f43fad75a1ull -> 0x2fff8a1132834fe4ull [PAR-ORDERS-3 f4]
// Integrated order and margin rules re-harvested it once on the integrated tree (main 962960b3 and the
// wave-J picks) with PINEFORGE_QUIET_BAR_HARVEST; the same harvest against
// main reproduces every old row. 220 of 276 runs move or are new (the four
// ThrottledStopEntry runs, the fixture lane W3B-ENG-GRID added so the probe's
// ThrottledReopens gate is still taken live), each marked with the pick(s) at
// whose boundary it moved (a harvest at every pick); an instrumented copy of
// the adapter (scratch only) shows the rule of each such pick firing in the
// run on the final tree, or, marked superseded, firing in it at the boundary
// before the named later pick and not after it. The rules are TradingView's
// (each lane's tests/fixtures tapes):
//   MarginCalls/0/1: boundary 0x9ffada7afff423a5ull -> 0x7685d0a40457d46full, rows 0xf1451bf046aea2aeull -> 0xaafecdc80e0c12a1ull [W3B F02 ledger booking]
//   MarginCalls/0/0: boundary 0x9ffada7afff423a5ull -> 0x7685d0a40457d46full [W3B F02 ledger booking]
//   MarginCallCycles/0/1: boundary 0x53630c222ae9b1a8ull -> 0x29243afd7d418ddbull, rows 0x26e80eef46f3b822ull -> 0xe34f9967f487081cull, final_hash 0x9dea3ea1d3cbc012ull -> 0x37573440557d0725ull [W3B void exit]
//   MarginCallCycles/0/0: boundary 0x53630c222ae9b1a8ull -> 0x29243afd7d418ddbull, final_hash 0x9dea3ea1d3cbc012ull -> 0x37573440557d0725ull [W3B void exit]
//   MarginCallCycles/1/1: boundary 0xd66af1875ed2e747ull -> 0xf4bc0848f6756193ull, rows 0xffa2470471097d1dull -> 0x533d78ca092362aaull [W3B F02 ledger booking]
//   MarginCallCycles/1/0: boundary 0xd66af1875ed2e747ull -> 0xf4bc0848f6756193ull [W3B F02 ledger booking]
//   ThrottledStopEntry/0/1: a new run [the ThrottledStopEntry fixture (W3B-ENG-GRID)]
//   ThrottledStopEntry/0/0: a new run [the ThrottledStopEntry fixture (W3B-ENG-GRID)]
//   ThrottledStopEntry/1/1: a new run [the ThrottledStopEntry fixture (W3B-ENG-GRID)]
//   ThrottledStopEntry/1/0: a new run [the ThrottledStopEntry fixture (W3B-ENG-GRID)]
//   CalcOnFills/0/1: boundary 0x109b8bbd2db3c39cull -> 0xfc8d0fb60bd5bfaaull, rows 0x4990637dd008c142ull -> 0x48055db8ef32071cull, final_hash 0x23caae4465e49b8dull -> 0xeef2208a06cbc6f1ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   CalcOnFills/0/0: boundary 0x109b8bbd2db3c39cull -> 0xfc8d0fb60bd5bfaaull, final_hash 0x23caae4465e49b8dull -> 0xeef2208a06cbc6f1ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   CalcOnFills/1/1: boundary 0x0e2860d938b1d36dull -> 0x64b0e03ae12cf797ull, rows 0xfe826221acbd42c3ull -> 0x087cb3f69b4b45b9ull, final_hash 0x1ae91d50d6762fd0ull -> 0x1e6e74d40df79e1eull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   CalcOnFills/1/0: boundary 0x0e2860d938b1d36dull -> 0x64b0e03ae12cf797ull, final_hash 0x1ae91d50d6762fd0ull -> 0x1e6e74d40df79e1eull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   CloseOrders/0/1: boundary 0xb27e9cfcbfee41d3ull -> 0x184e8d327c5e2707ull, rows 0x0033c4a6a644f0ddull -> 0xe6ad79a7e9fad579ull, trades 0xbc944a52841481b1ull -> 0x18d35429ed7abeedull, final_hash 0xbedbc1183b7526a1ull -> 0xf3223f1237a95489ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   CloseOrders/0/0: boundary 0xb27e9cfcbfee41d3ull -> 0x184e8d327c5e2707ull, trades 0xbc944a52841481b1ull -> 0x18d35429ed7abeedull, final_hash 0xbedbc1183b7526a1ull -> 0xf3223f1237a95489ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   CloseOrders/1/1: boundary 0xff96b9591f72f309ull -> 0xb4e85bb5577186c9ull, rows 0x5aaa3b2f562a501dull -> 0xc0c9c380b8d2c546ull, trades 0x4cdcb678c06d1a59ull -> 0x30b8367772531729ull, final_hash 0xc542c7fb8bb5559dull -> 0xb29e5a815acd8d0dull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   CloseOrders/1/0: boundary 0xff96b9591f72f309ull -> 0xb4e85bb5577186c9ull, trades 0x4cdcb678c06d1a59ull -> 0x30b8367772531729ull, final_hash 0xc542c7fb8bb5559dull -> 0xb29e5a815acd8d0dull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   CloseOrdersSlipped/0/1: rows 0xb1042b50a92de9a0ull -> 0xf5ebf3cacf1bb613ull [W3B F02 first id; W5 C1]
//   CloseOrdersSlipped/1/1: rows 0xa2710dbb1c8a57edull -> 0x5c384d163976870full [W3B F02 first id; W5 C1]
//   IntradayLoss/0/1: boundary 0x8a9bd5dd1429352eull -> 0x392fac4b53eaad92ull, rows 0x616b96966292e8adull -> 0xe02291acf9ac772dull, final_hash 0xc14ffe9c379fbee2ull -> 0x46bb7e611ca6e1c8ull [W8A R4]
//   IntradayLoss/0/0: boundary 0x8a9bd5dd1429352eull -> 0x392fac4b53eaad92ull, final_hash 0xc14ffe9c379fbee2ull -> 0x46bb7e611ca6e1c8ull [W8A R4]
//   IntradayLoss/1/1: boundary 0x1a92d1a03b233c6cull -> 0xeed99e6cc52c2efcull, rows 0x3382648892a694c4ull -> 0xafa99e76c624b49aull, final_hash 0x66f4f2fe8b455019ull -> 0x472c0f68bec82bf7ull [W8A R4]
//   IntradayLoss/1/0: boundary 0x1a92d1a03b233c6cull -> 0xeed99e6cc52c2efcull, final_hash 0x66f4f2fe8b455019ull -> 0x472c0f68bec82bf7ull [W8A R4]
//   SameBarBatch/0/1: boundary 0x85b57cf2c67fbdd6ull -> 0x1ee4d2724cccff28ull, rows 0xdf711eb77d489011ull -> 0xf20f7ef590b39dcdull [W3B F02 first id]
//   SameBarBatch/0/0: boundary 0x85b57cf2c67fbdd6ull -> 0x1ee4d2724cccff28ull [W3B F02 first id]
//   SameBarBatch/1/1: boundary 0x5d280dcf47a7af5bull -> 0xbd6e0d279e9729e6ull, rows 0x987f9a54f93d934eull -> 0xeb4f5e6198dd0178ull [W3B F02 first id]
//   SameBarBatch/1/0: boundary 0x5d280dcf47a7af5bull -> 0xbd6e0d279e9729e6ull [W3B F02 first id]
//   Random01/0/1: boundary 0xe7fdfddc42a2ae75ull -> 0xb7cb18e9c32443c1ull, rows 0x0b38785d82bc8fe6ull -> 0xf4ebe6782bc3ee5eull, trades 0xf2ae7ef9674d4425ull -> 0xe6d673a2f0d40429ull, final_hash 0x16fe00b5a88e8ff2ull -> 0x44b3af95af8e40ebull [W3B F02 ledger booking; W3B void exit]
//   Random01/0/0: boundary 0xe7fdfddc42a2ae75ull -> 0xb7cb18e9c32443c1ull, trades 0xf2ae7ef9674d4425ull -> 0xe6d673a2f0d40429ull, final_hash 0x16fe00b5a88e8ff2ull -> 0x44b3af95af8e40ebull [W3B F02 ledger booking; W3B void exit]
//   Random01/1/1: boundary 0x64e7087d99c04c46ull -> 0xd8ef670e43a3f4ffull, rows 0x1c0e119f02f64ddeull -> 0x6e941c1e9e09aa71ull, trades 0x64f480bfff90f76aull -> 0x8b2f1d5ce5ba6fb9ull, final_hash 0xb0114372fd93a01cull -> 0x517f790462c7efb9ull [W3B F02 ledger booking; W3B void exit]
//   Random01/1/0: boundary 0x64e7087d99c04c46ull -> 0xd8ef670e43a3f4ffull, trades 0x64f480bfff90f76aull -> 0x8b2f1d5ce5ba6fb9ull, final_hash 0xb0114372fd93a01cull -> 0x517f790462c7efb9ull [W3B F02 ledger booking; W3B void exit]
//   Random02/0/1: boundary 0x8a2b805556d22659ull -> 0x110e0c47b38884fdull, rows 0xce086fbf3b8296e5ull -> 0xedcdbd9e14af6a21ull, trades 0x41793244d920be3dull -> 0x7a3972561c477964ull, final_hash 0x5221fce916020c33ull -> 0x39b31da3cd2bb72cull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F19c]
//   Random02/0/0: boundary 0x8a2b805556d22659ull -> 0x110e0c47b38884fdull, trades 0x41793244d920be3dull -> 0x7a3972561c477964ull, final_hash 0x5221fce916020c33ull -> 0x39b31da3cd2bb72cull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F19c]
//   Random02/1/1: boundary 0x844819f3aaccd232ull -> 0xa45a30c7d9cff5b7ull, rows 0x74fc5a6e6a256e36ull -> 0x4fb7e76741a52631ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random02/1/0: boundary 0x844819f3aaccd232ull -> 0xa45a30c7d9cff5b7ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random03/0/1: boundary 0x2dad9d24e763c932ull -> 0xacc2755c7089fb70ull, rows 0xa3f6fa59cf96ba52ull -> 0x9bf3ecdb24c64985ull, trades 0x8bd01a3594893c29ull -> 0x6ed2b968ae7e07fcull, final_hash 0xeb202b23d902f8b8ull -> 0x16b4269636eeaf7aull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random03/0/0: boundary 0x2dad9d24e763c932ull -> 0xacc2755c7089fb70ull, trades 0x8bd01a3594893c29ull -> 0x6ed2b968ae7e07fcull, final_hash 0xeb202b23d902f8b8ull -> 0x16b4269636eeaf7aull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random03/1/1: boundary 0x7196371dde7bb130ull -> 0x1c932bfdca73b86bull, rows 0xbdf7be966e72b156ull -> 0x4cd3711ffc545640ull, trades 0xde85b8fe81a28e59ull -> 0x80ca2343fcd2c1d0ull, final_hash 0x92f95865ffb213eeull -> 0x5e606ff70d525f5bull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random03/1/0: boundary 0x7196371dde7bb130ull -> 0x1c932bfdca73b86bull, trades 0xde85b8fe81a28e59ull -> 0x80ca2343fcd2c1d0ull, final_hash 0x92f95865ffb213eeull -> 0x5e606ff70d525f5bull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random04/0/1: boundary 0x9d74676f534d8b76ull -> 0x3f2fc4283afc7cc4ull, rows 0xdb1c5eb0cb9f6c32ull -> 0xb7e20a93376bfe8bull, trades 0x38df0af477021418ull -> 0xcc6cf8406a1f71a0ull, final_hash 0x82a419ac37909af3ull -> 0xec2f788ae1bef8fcull, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Random04/0/0: boundary 0x9d74676f534d8b76ull -> 0x3f2fc4283afc7cc4ull, trades 0x38df0af477021418ull -> 0xcc6cf8406a1f71a0ull, final_hash 0x82a419ac37909af3ull -> 0xec2f788ae1bef8fcull, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Random04/1/1: boundary 0x19cdc09e2267df5aull -> 0xadf2b572cb770a1cull, rows 0x7eca887896ce161bull -> 0x4a54644e7d763961ull, trades 0x28a43578727c43b5ull -> 0x3659e955e5220f85ull, final_hash 0x350e10b2e19f0b44ull -> 0xa75420d0ae9c3b6eull, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Random04/1/0: boundary 0x19cdc09e2267df5aull -> 0xadf2b572cb770a1cull, trades 0x28a43578727c43b5ull -> 0x3659e955e5220f85ull, final_hash 0x350e10b2e19f0b44ull -> 0xa75420d0ae9c3b6eull, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; R1-CONSOLIDATE R1]
//   Random05/0/1: boundary 0xac397a37be0d4789ull -> 0x5288fe5363963744ull, rows 0x64b7bb57706476b6ull -> 0x83a7124d23410b32ull, final_hash 0x85274de8bea42d05ull -> 0xd3a0f35947f3607full [W3B F02 ledger booking; W8A R4]
//   Random05/0/0: boundary 0xac397a37be0d4789ull -> 0x5288fe5363963744ull, final_hash 0x85274de8bea42d05ull -> 0xd3a0f35947f3607full [W3B F02 ledger booking; W8A R4]
//   Random05/1/1: boundary 0xbd96a4fdd0383edbull -> 0x13a36719393c2baeull, rows 0xdcb784e78fba749eull -> 0xeed6589421e8cda7ull, final_hash 0x919116731d265d3dull -> 0x1c58bcc76863fb17ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8A R4]
//   Random05/1/0: boundary 0xbd96a4fdd0383edbull -> 0x13a36719393c2baeull, final_hash 0x919116731d265d3dull -> 0x1c58bcc76863fb17ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8A R4]
//   Random06/0/1: boundary 0x7deef79bd0217f64ull -> 0x163e7663afe28a2dull, rows 0xd166805cc595f38eull -> 0x7a488bb30d99363eull, trades 0x75cd705050ee6ca5ull -> 0x9703eeb61cd7387bull, final_hash 0x4c7c821f90e38cccull -> 0xa030d47050bdffdaull, trade_count 13 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R-B]
//   Random06/0/0: boundary 0x7deef79bd0217f64ull -> 0x163e7663afe28a2dull, trades 0x75cd705050ee6ca5ull -> 0x9703eeb61cd7387bull, final_hash 0x4c7c821f90e38cccull -> 0xa030d47050bdffdaull, trade_count 13 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R-B]
//   Random06/1/1: boundary 0x8a1bb21a5e64fed9ull -> 0x0a9324ccde3f4915ull, rows 0x7d881d1a93512848ull -> 0x6239cc3c60c5fd6eull, trades 0x5f84022dee0bd36full -> 0x11227961f96cbcc2ull, final_hash 0xaa8716ffbdfd11b2ull -> 0x4b67e46b5a3f02a4ull, trade_count 13 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R-B]
//   Random06/1/0: boundary 0x8a1bb21a5e64fed9ull -> 0x0a9324ccde3f4915ull, trades 0x5f84022dee0bd36full -> 0x11227961f96cbcc2ull, final_hash 0xaa8716ffbdfd11b2ull -> 0x4b67e46b5a3f02a4ull, trade_count 13 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R-B]
//   Random07/0/1: boundary 0xe6120913fe5da50dull -> 0x974115e531c0338full, rows 0xe90b62d77e4625b7ull -> 0x9d4ec9276f34e75dull, final_hash 0xbc6f67df5b0f0b2full -> 0x1a375024019a0553ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random07/0/0: boundary 0xe6120913fe5da50dull -> 0x974115e531c0338full, final_hash 0xbc6f67df5b0f0b2full -> 0x1a375024019a0553ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random07/1/1: boundary 0xe2c3492a3155bf7dull -> 0x9cd7a2146d1dc819ull, rows 0x0e5f1aa6cabc3a32ull -> 0x29d399651502d791ull, final_hash 0xbad1ae57e202b2d0ull -> 0xd9742bccbe934936ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random07/1/0: boundary 0xe2c3492a3155bf7dull -> 0x9cd7a2146d1dc819ull, final_hash 0xbad1ae57e202b2d0ull -> 0xd9742bccbe934936ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random08/0/1: boundary 0x0a3af182d33c479aull -> 0xd8361e46c395ccb5ull, rows 0xc91b237d10b90ecbull -> 0x5aa540a27984a70aull, trades 0x68ebab74d498abedull -> 0xe67dcbbac61f0c9full, final_hash 0x1930dc38f4f605fbull -> 0x818b37eba85784f1ull, boundary_count 93 -> 95, trade_count 24 -> 26 [W3B void exit; W4 F19c; W8A R-B]
//   Random08/0/0: boundary 0x0a3af182d33c479aull -> 0xd8361e46c395ccb5ull, trades 0x68ebab74d498abedull -> 0xe67dcbbac61f0c9full, final_hash 0x1930dc38f4f605fbull -> 0x818b37eba85784f1ull, boundary_count 93 -> 95, trade_count 24 -> 26 [W3B void exit; W4 F19c; W8A R-B]
//   Random08/1/1: boundary 0xc981400f75b65614ull -> 0x5c65b6eaad7034c5ull, rows 0xb37d8f41ed349758ull -> 0x51bf07a4a66e31a1ull, trades 0x84ec2499efb30a9eull -> 0x071e4e261711abeeull, final_hash 0xe48afc5e8a67e872ull -> 0x8eb670e9d6661682ull, boundary_count 93 -> 95, trade_count 24 -> 26 [W3B void exit; W8A R-B]
//   Random08/1/0: boundary 0xc981400f75b65614ull -> 0x5c65b6eaad7034c5ull, trades 0x84ec2499efb30a9eull -> 0x071e4e261711abeeull, final_hash 0xe48afc5e8a67e872ull -> 0x8eb670e9d6661682ull, boundary_count 93 -> 95, trade_count 24 -> 26 [W3B void exit; W8A R-B]
//   Random09/0/1: boundary 0xaaff8dcd840f16ceull -> 0x92e8370ab3e727c0ull, rows 0x9021538022cf9b9bull -> 0x672a4666a377cd09ull, final_hash 0xbbe3c07366b0cbeaull -> 0x306c858f362bd294ull [W3B void exit; W8A R4]
//   Random09/0/0: boundary 0xaaff8dcd840f16ceull -> 0x92e8370ab3e727c0ull, final_hash 0xbbe3c07366b0cbeaull -> 0x306c858f362bd294ull [W3B void exit; W8A R4]
//   Random09/1/1: boundary 0x026e829145cad6f5ull -> 0xf7f7c43e037a49b5ull, rows 0x32ca6bae685cea43ull -> 0x12ed3c4db0e659e5ull, final_hash 0xc55c597c6508d557ull -> 0x355ede665029e361ull [W3B void exit; W8A R4]
//   Random09/1/0: boundary 0x026e829145cad6f5ull -> 0xf7f7c43e037a49b5ull, final_hash 0xc55c597c6508d557ull -> 0x355ede665029e361ull [W3B void exit; W8A R4]
//   Random10/0/1: boundary 0x53a92b8342582407ull -> 0xaaa0d5096796399dull, rows 0x337fd61947e125a0ull -> 0x8951026f85a19c95ull, trades 0xaae6484f97956d07ull -> 0x4bf91f9abde25f6eull, final_hash 0xfb592dc1ad328c0bull -> 0xff504d50c65ba2feull, boundary_count 67 -> 62, trade_count 23 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random10/0/0: boundary 0x53a92b8342582407ull -> 0xaaa0d5096796399dull, trades 0xaae6484f97956d07ull -> 0x4bf91f9abde25f6eull, final_hash 0xfb592dc1ad328c0bull -> 0xff504d50c65ba2feull, boundary_count 67 -> 62, trade_count 23 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random10/1/1: boundary 0x3af283057bf553afull -> 0xb10de9f0194c4cd0ull, rows 0xd948d5022e691361ull -> 0x4f457d291e5d1b50ull, trades 0x724c585ad13c935dull -> 0x36fb31bb06edb88cull, final_hash 0x794b361143554e09ull -> 0x86f7243983d16b95ull, boundary_count 67 -> 62, trade_count 23 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random10/1/0: boundary 0x3af283057bf553afull -> 0xb10de9f0194c4cd0ull, trades 0x724c585ad13c935dull -> 0x36fb31bb06edb88cull, final_hash 0x794b361143554e09ull -> 0x86f7243983d16b95ull, boundary_count 67 -> 62, trade_count 23 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random11/0/1: boundary 0x9f99f3ad7d35ba23ull -> 0xc2d40e2309498204ull, rows 0x29a35fd6705cc48aull -> 0x47ab72d92cd1a804ull, final_hash 0x8235cad2a6dfb3f3ull -> 0xb89b1233521240a5ull [W3B F02 first id; W3B void exit; W8A R4]
//   Random11/0/0: boundary 0x9f99f3ad7d35ba23ull -> 0xc2d40e2309498204ull, final_hash 0x8235cad2a6dfb3f3ull -> 0xb89b1233521240a5ull [W3B void exit; W8A R4]
//   Random11/1/1: boundary 0xf6fb4588ed987e13ull -> 0x43ec3bbaca91488aull, rows 0x7dcd8b5314fb7562ull -> 0x8b43e1bf1c0c5ffbull, final_hash 0xb44ac10707d01de6ull -> 0x54c5d31ee5a16684ull [W3B F02 first id; W3B void exit; W5 C1; W8A R4]
//   Random11/1/0: boundary 0xf6fb4588ed987e13ull -> 0x43ec3bbaca91488aull, final_hash 0xb44ac10707d01de6ull -> 0x54c5d31ee5a16684ull [W3B F02 first id; W3B void exit; W8A R4]
//   Random12/0/1: boundary 0xc02247ff66b0dc87ull -> 0xbc3686bf9433a52eull, rows 0xf39477bfa32bb689ull -> 0xaec3d3079e6c1521ull, trades 0xf60b6b66546787a7ull -> 0xe801e0d8eaffcc6bull, final_hash 0x5f0b7200f4ecdfe1ull -> 0x347aaf5cd70466caull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random12/0/0: boundary 0xc02247ff66b0dc87ull -> 0xbc3686bf9433a52eull, trades 0xf60b6b66546787a7ull -> 0xe801e0d8eaffcc6bull, final_hash 0x5f0b7200f4ecdfe1ull -> 0x347aaf5cd70466caull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random12/1/1: boundary 0xfcd62d0327e0553aull -> 0x8647fe7278804323ull, rows 0xf36949e9fad408efull -> 0x3b87cd70a81d2133ull, trades 0xfc32c809c37c8290ull -> 0x16fca020c807a384ull, final_hash 0x84a69af72aae96d9ull -> 0x42a73d638c1997b3ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random12/1/0: boundary 0xfcd62d0327e0553aull -> 0x8647fe7278804323ull, trades 0xfc32c809c37c8290ull -> 0x16fca020c807a384ull, final_hash 0x84a69af72aae96d9ull -> 0x42a73d638c1997b3ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random13/0/1: boundary 0x53be6a77e760fe0bull -> 0x56b98418406a893aull, rows 0xe1b3dac90adb9f4bull -> 0xfbcef4d1953ddd45ull, trades 0x9b711a1ad7f0af2bull -> 0xcdf7b5ce1f4314d9ull, final_hash 0xafd98319ef581f61ull -> 0x4294104ba715c4e5ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random13/0/0: boundary 0x53be6a77e760fe0bull -> 0x56b98418406a893aull, trades 0x9b711a1ad7f0af2bull -> 0xcdf7b5ce1f4314d9ull, final_hash 0xafd98319ef581f61ull -> 0x4294104ba715c4e5ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random13/1/1: boundary 0xd238668589210027ull -> 0x145ca3678c5067c1ull, rows 0xc4b7dac2b95e01fbull -> 0x4f73ce76a795a693ull, trades 0x78cbd8f6435e4796ull -> 0xb3e3251fdef3358cull, final_hash 0xb4b9d6f51a69342full -> 0x81d5b4683e107c50ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random13/1/0: boundary 0xd238668589210027ull -> 0x145ca3678c5067c1ull, trades 0x78cbd8f6435e4796ull -> 0xb3e3251fdef3358cull, final_hash 0xb4b9d6f51a69342full -> 0x81d5b4683e107c50ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random14/0/1: boundary 0xd37abe66ab158e44ull -> 0x8102343dedc7f9baull, rows 0x38cb950f5ceb9d9cull -> 0x419caa2f1494ac0aull, final_hash 0x9d488869e9756d89ull -> 0xf4b4d3629853f062ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random14/0/0: boundary 0xd37abe66ab158e44ull -> 0x8102343dedc7f9baull, final_hash 0x9d488869e9756d89ull -> 0xf4b4d3629853f062ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random14/1/1: boundary 0xb8392469a2a0abfeull -> 0x295206578d5ff480ull, rows 0xfed8161637d6c938ull -> 0x281d0596aee9b7e0ull, final_hash 0x04b4096b966c585cull -> 0x441179a0f3e73edfull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random14/1/0: boundary 0xb8392469a2a0abfeull -> 0x295206578d5ff480ull, final_hash 0x04b4096b966c585cull -> 0x441179a0f3e73edfull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random15/0/1: boundary 0x1fc67d9462b82276ull -> 0xb3ea7ad42aa97779ull, rows 0x167381a97aa1c870ull -> 0xbe96e9e530c967c1ull, trades 0xc7b14196e7b743c6ull -> 0x7408d19137f1009aull, final_hash 0x69f92f0d300a126eull -> 0x33f7d111d486ddedull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random15/0/0: boundary 0x1fc67d9462b82276ull -> 0xb3ea7ad42aa97779ull, trades 0xc7b14196e7b743c6ull -> 0x7408d19137f1009aull, final_hash 0x69f92f0d300a126eull -> 0x33f7d111d486ddedull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random15/1/1: boundary 0xbbbd08da5449bc19ull -> 0x3835c1c95b71c190ull, rows 0x2a9a6d807f0676baull -> 0xc7dddf092d2d415bull, trades 0x9e6d92b9d40ff818ull -> 0x8c47d39a73e36388ull, final_hash 0xe8dd6d8df584c6d6ull -> 0xebe3ce184f432170ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random15/1/0: boundary 0xbbbd08da5449bc19ull -> 0x3835c1c95b71c190ull, trades 0x9e6d92b9d40ff818ull -> 0x8c47d39a73e36388ull, final_hash 0xe8dd6d8df584c6d6ull -> 0xebe3ce184f432170ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random16/0/1: boundary 0xe8851a2e0e645003ull -> 0x586e2a0af3b884eeull, rows 0xcfab7fb0e8c24b17ull -> 0x487f8658f4ce0da9ull, trades 0x6889115fd9a0fe41ull -> 0xbb86ab41adee8d23ull, final_hash 0x5639dcc11e103f25ull -> 0x3d540c1799b82d36ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random16/0/0: boundary 0xe8851a2e0e645003ull -> 0x586e2a0af3b884eeull, trades 0x6889115fd9a0fe41ull -> 0xbb86ab41adee8d23ull, final_hash 0x5639dcc11e103f25ull -> 0x3d540c1799b82d36ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random16/1/1: boundary 0x431440275998e000ull -> 0x09fefcd04a59b9ceull, rows 0x90d12ea4ed48dd05ull -> 0xbe70fa5a6c43d5cdull, trades 0x552b70400304fd25ull -> 0x5f87751701a631a7ull, final_hash 0xf7e82ef73f56a2eeull -> 0xa979bdea5746599bull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random16/1/0: boundary 0x431440275998e000ull -> 0x09fefcd04a59b9ceull, trades 0x552b70400304fd25ull -> 0x5f87751701a631a7ull, final_hash 0xf7e82ef73f56a2eeull -> 0xa979bdea5746599bull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random17/0/1: boundary 0xf4b303a1ef4696f7ull -> 0x4f041987fe01e1c2ull, rows 0x6417861b10d32340ull -> 0xc2f61e906254c6ceull, final_hash 0xa61332be53034674ull -> 0xe5b43a4ee15652b7ull [W3B void exit; W8A R4]
//   Random17/0/0: boundary 0xf4b303a1ef4696f7ull -> 0x4f041987fe01e1c2ull, final_hash 0xa61332be53034674ull -> 0xe5b43a4ee15652b7ull [W3B void exit; W8A R4]
//   Random17/1/1: boundary 0x4fbe2d70efbe24eaull -> 0x051ecf9eee42ea17ull, rows 0xaf770da711891f5aull -> 0x52f90b40b96ddaf8ull, final_hash 0x6665febf6fb7f354ull -> 0xb499c267440294d9ull [W3B void exit; W8A R4]
//   Random17/1/0: boundary 0x4fbe2d70efbe24eaull -> 0x051ecf9eee42ea17ull, final_hash 0x6665febf6fb7f354ull -> 0xb499c267440294d9ull [W3B void exit; W8A R4]
//   Random18/0/1: boundary 0xf434360cb53f77baull -> 0x46c44a4b3f43d1f1ull, rows 0xff5d4060a3fafb03ull -> 0x162fb95afde1b922ull, trades 0x5f03c99e6854a46aull -> 0xd8b1ce3cab1f5711ull, final_hash 0xe0f82ba48054cc9cull -> 0x65cc4963fe02e966ull, boundary_count 66 -> 75, trade_count 3 -> 9 [W3B void exit; W4 F19c; W8A R4; R1-CONSOLIDATE R1]
//   Random18/0/0: boundary 0xf434360cb53f77baull -> 0x46c44a4b3f43d1f1ull, trades 0x5f03c99e6854a46aull -> 0xd8b1ce3cab1f5711ull, final_hash 0xe0f82ba48054cc9cull -> 0x65cc4963fe02e966ull, boundary_count 66 -> 75, trade_count 3 -> 9 [W3B void exit; W4 F19c; W8A R4; R1-CONSOLIDATE R1]
//   Random18/1/1: boundary 0x7b6ad000002b1959ull -> 0x28d9f94548ee4134ull, rows 0x70472dcb4abe021full -> 0xf279e0c2d7ad4a08ull, final_hash 0x73a5afc061a888aaull -> 0xc8fcaa37ad2681ecull [W3B void exit; W8A R4]
//   Random18/1/0: boundary 0x7b6ad000002b1959ull -> 0x28d9f94548ee4134ull, final_hash 0x73a5afc061a888aaull -> 0xc8fcaa37ad2681ecull [W3B void exit; W8A R4]
//   Random19/0/1: boundary 0xa21f7b0b62d72170ull -> 0x2578d7b317dd9becull, rows 0xda14d42130450ee8ull -> 0x59557f1fefa231afull, trades 0x95d7b888983ad8e6ull -> 0x0713a3bde745d7edull, final_hash 0x0bcf8b1fde6775f8ull -> 0x7e530ea7e9bb00d6ull, trade_count 10 -> 11 [W3B F02 first id; W3B void exit; W4 F19a; W8A R-B]
//   Random19/0/0: boundary 0xa21f7b0b62d72170ull -> 0x2578d7b317dd9becull, trades 0x95d7b888983ad8e6ull -> 0x0713a3bde745d7edull, final_hash 0x0bcf8b1fde6775f8ull -> 0x7e530ea7e9bb00d6ull, trade_count 10 -> 11 [W3B F02 first id; W3B void exit; W4 F19a; W8A R-B]
//   Random19/1/1: boundary 0xceae18544190aae2ull -> 0x11fcb5008bfc8542ull, rows 0x7d8104e455ec01f8ull -> 0x181811064366b797ull, trades 0x011bec7774b82ec9ull -> 0xfc6798fec1de6897ull, final_hash 0x426c72d5bce82609ull -> 0xb5b2ab25557d9ce4ull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F19a; W8A R-B]
//   Random19/1/0: boundary 0xceae18544190aae2ull -> 0x11fcb5008bfc8542ull, trades 0x011bec7774b82ec9ull -> 0xfc6798fec1de6897ull, final_hash 0x426c72d5bce82609ull -> 0xb5b2ab25557d9ce4ull, trade_count 11 -> 12 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F19a; W8A R-B]
//   Random20/0/1: boundary 0x6d39d123fcb64c3cull -> 0x4795ce55e278f092ull, rows 0x4350e4a911697ba6ull -> 0x6739def4111d99a6ull, trades 0x4ae8ba38071c5c60ull -> 0x3d398549696d4c46ull, final_hash 0x2fff8a1132834fe4ull -> 0x29e3be3fcc918072ull, boundary_count 69 -> 67, trade_count 21 -> 20 [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random20/0/0: boundary 0x6d39d123fcb64c3cull -> 0x4795ce55e278f092ull, trades 0x4ae8ba38071c5c60ull -> 0x3d398549696d4c46ull, final_hash 0x2fff8a1132834fe4ull -> 0x29e3be3fcc918072ull, boundary_count 69 -> 67, trade_count 21 -> 20 [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random20/1/1: boundary 0x4b8bcf5ef1f015c5ull -> 0xa04d5df6a8012a95ull, rows 0x6e2d790aa8a7762bull -> 0xfb09750b63c74c91ull, trades 0x57a697ba56dd611eull -> 0xfccf9cfafc0d59f2ull, final_hash 0xd3e60d6fda04adbeull -> 0x84804b1c9915de38ull, boundary_count 72 -> 70, trade_count 21 -> 20 [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random20/1/0: boundary 0x4b8bcf5ef1f015c5ull -> 0xa04d5df6a8012a95ull, trades 0x57a697ba56dd611eull -> 0xfccf9cfafc0d59f2ull, final_hash 0xd3e60d6fda04adbeull -> 0x84804b1c9915de38ull, boundary_count 72 -> 70, trade_count 21 -> 20 [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random21/0/1: boundary 0xd7b52779988b5cfaull -> 0x26729ac375542b71ull, rows 0xcfddcd52fb629169ull -> 0x2ea4f6970b51e0c9ull, trades 0xbc89178a735678f6ull -> 0x44d2a25d5d3d9991ull, final_hash 0xfd9b7e4dad3197b5ull -> 0x274d05295edf06ecull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random21/0/0: boundary 0xd7b52779988b5cfaull -> 0x26729ac375542b71ull, trades 0xbc89178a735678f6ull -> 0x44d2a25d5d3d9991ull, final_hash 0xfd9b7e4dad3197b5ull -> 0x274d05295edf06ecull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random21/1/1: boundary 0x1c515b9e6cd109a3ull -> 0x51dde7af0f801ff0ull, rows 0xaa94d0f54845ee02ull -> 0xed6bda6ff2e91c25ull, trades 0x0cb28a314aa970aeull -> 0xacfc14dbfb99da34ull, final_hash 0x29fa4e20de356d85ull -> 0xd0b5041d0d30d22bull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random21/1/0: boundary 0x1c515b9e6cd109a3ull -> 0x51dde7af0f801ff0ull, trades 0x0cb28a314aa970aeull -> 0xacfc14dbfb99da34ull, final_hash 0x29fa4e20de356d85ull -> 0xd0b5041d0d30d22bull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random22/0/1: boundary 0x79adc16250cf8292ull -> 0x3c35d0fc3409545aull, rows 0x2512a0afd913906aull -> 0x289459a9d83dcf63ull, trades 0xedb01aeb6057c25bull -> 0x43bb057df8787cb2ull, final_hash 0x1d49ae94182c6dc3ull -> 0xc4d805069c4a36b4ull [W3B void exit]
//   Random22/0/0: boundary 0x79adc16250cf8292ull -> 0x3c35d0fc3409545aull, trades 0xedb01aeb6057c25bull -> 0x43bb057df8787cb2ull, final_hash 0x1d49ae94182c6dc3ull -> 0xc4d805069c4a36b4ull [W3B void exit]
//   Random22/1/1: boundary 0x301434ca9762fba0ull -> 0x46d42b9bf96f8dbfull, rows 0x9371e473c135020full -> 0xc61ebe11092e9bb7ull, trades 0x70ac53cf16690a86ull -> 0x19422223060a03fbull, final_hash 0xaadd4e3cb0a37251ull -> 0xaf77291e8769d31full [W3B void exit]
//   Random22/1/0: boundary 0x301434ca9762fba0ull -> 0x46d42b9bf96f8dbfull, trades 0x70ac53cf16690a86ull -> 0x19422223060a03fbull, final_hash 0xaadd4e3cb0a37251ull -> 0xaf77291e8769d31full [W3B void exit]
//   Random23/0/1: boundary 0xbf93319ca8e8ed61ull -> 0x8b54ce1fd52b1a9aull, rows 0x178099cac4dd9abfull -> 0x224cb5ae0f1ac93full, final_hash 0x160121fb8a6ad628ull -> 0x4133f7bb6954349aull [W8A R4]
//   Random23/0/0: boundary 0xbf93319ca8e8ed61ull -> 0x8b54ce1fd52b1a9aull, final_hash 0x160121fb8a6ad628ull -> 0x4133f7bb6954349aull [W8A R4]
//   Random23/1/1: boundary 0x03336650fccfc186ull -> 0x7b0357944761af1bull, rows 0x84fb2988132b6bdbull -> 0x176a0075bce64b8full, final_hash 0x54a3c7db6bc08316ull -> 0x8a0e000ca7692e34ull [W8A R4]
//   Random23/1/0: boundary 0x03336650fccfc186ull -> 0x7b0357944761af1bull, final_hash 0x54a3c7db6bc08316ull -> 0x8a0e000ca7692e34ull [W8A R4]
//   Random24/0/1: boundary 0x21714f0414285779ull -> 0xae7998ad09f09f7aull, rows 0x8e07ee97e3c18592ull -> 0x2e078b985c070260ull, final_hash 0x9b4982cc0c9d5836ull -> 0x1854a1f9f4a3d97bull [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Random24/0/0: boundary 0x21714f0414285779ull -> 0xae7998ad09f09f7aull, final_hash 0x9b4982cc0c9d5836ull -> 0x1854a1f9f4a3d97bull [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Random24/1/1: boundary 0x104927385caf1bafull -> 0x1defabc343733710ull, rows 0xb58d2d29b9934e0cull -> 0x5a31e5560954fd71ull, trades 0xe744bb83904b658aull -> 0x5971bdf0158339a3ull, final_hash 0x892eef5960b6186eull -> 0x29a17a681570c85bull [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Random24/1/0: boundary 0x104927385caf1bafull -> 0x1defabc343733710ull, trades 0xe744bb83904b658aull -> 0x5971bdf0158339a3ull, final_hash 0x892eef5960b6186eull -> 0x29a17a681570c85bull [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit]
//   Random25/0/1: boundary 0x7fe75851d29b5f6aull -> 0x871b48a97b54a1a7ull, rows 0xbd64625a7bcfb73cull -> 0xf85a29bfb38c03dfull, trades 0xf92cddf4fc024c49ull -> 0x38cd474fa60d28a1ull, final_hash 0xdbdc12e31962344aull -> 0x09b8a0954f3e27caull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random25/0/0: boundary 0x7fe75851d29b5f6aull -> 0x871b48a97b54a1a7ull, trades 0xf92cddf4fc024c49ull -> 0x38cd474fa60d28a1ull, final_hash 0xdbdc12e31962344aull -> 0x09b8a0954f3e27caull [W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random25/1/1: boundary 0x49f7049727341b3cull -> 0xa177541d9a0b1c6full, rows 0x4023f4c7efa8cdacull -> 0xc3a837662f5bbacdull, trades 0xf92cddf4fc024c49ull -> 0x38cd474fa60d28a1ull, final_hash 0x1e3a08e1516ae4beull -> 0x175ccb5de5ff9ff6ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08]
//   Random25/1/0: boundary 0x49f7049727341b3cull -> 0xa177541d9a0b1c6full, trades 0xf92cddf4fc024c49ull -> 0x38cd474fa60d28a1ull, final_hash 0x1e3a08e1516ae4beull -> 0x175ccb5de5ff9ff6ull [W3B F02 ledger booking; W3B void exit; W4 F08]
//   Random26/0/1: boundary 0xca8049a8b96e9724ull -> 0x745f6d660f0ff7c1ull, rows 0xc7e39193f4b07aa7ull -> 0x3fe4ca9a714df290ull, trades 0xd9522717c794d53bull -> 0x44110f44174fa225ull, final_hash 0xf4e31e8175400963ull -> 0x7400318cf813e724ull, trade_count 12 -> 11 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1]
//   Random26/0/0: boundary 0xca8049a8b96e9724ull -> 0x745f6d660f0ff7c1ull, trades 0xd9522717c794d53bull -> 0x44110f44174fa225ull, final_hash 0xf4e31e8175400963ull -> 0x7400318cf813e724ull, trade_count 12 -> 11 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random26/1/1: boundary 0x9c9ac48945130531ull -> 0x27527ee4f99b804dull, rows 0xeb4d985eb31f93e0ull -> 0xd7d832758f013ec4ull, trades 0xf7b8acd382701dd1ull -> 0x7762169e1cd29d9full, final_hash 0xecd913dc1c2bb6edull -> 0x89642d94f10f9107ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1]
//   Random26/1/0: boundary 0x9c9ac48945130531ull -> 0x27527ee4f99b804dull, trades 0xf7b8acd382701dd1ull -> 0x7762169e1cd29d9full, final_hash 0xecd913dc1c2bb6edull -> 0x89642d94f10f9107ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random27/0/1: boundary 0xa5ad84fe83acddfcull -> 0x9256b189ba68bea3ull, rows 0x4da695a0a63ae358ull -> 0x958d1671c170e18full [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random27/0/0: boundary 0xa5ad84fe83acddfcull -> 0x9256b189ba68bea3ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random27/1/1: boundary 0x67f5b41cf936747aull -> 0x505583c531027ba4ull, rows 0x06665f5393126836ull -> 0xb98058137450a938ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random27/1/0: boundary 0x67f5b41cf936747aull -> 0x505583c531027ba4ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random28/0/1: boundary 0x8b9cc3d4febe4c62ull -> 0x6a15e4675c7e99a1ull, rows 0x69471bc0f4097ac1ull -> 0x3530ef3b232b11e4ull, trades 0x7ee366b7feceed4eull -> 0xa35579679c597892ull, final_hash 0x373d1983261f87caull -> 0xfb480389d470203aull [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random28/0/0: boundary 0x8b9cc3d4febe4c62ull -> 0x6a15e4675c7e99a1ull, trades 0x7ee366b7feceed4eull -> 0xa35579679c597892ull, final_hash 0x373d1983261f87caull -> 0xfb480389d470203aull [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random28/1/1: boundary 0x57f3120e39e241ddull -> 0x7c85ce498057e507ull, rows 0x0a99bf96869493a4ull -> 0xd3dd35946efd7377ull, trades 0xee17522a5f3c15dfull -> 0xe8632e16032f1923ull, final_hash 0xe2efc2ce4ee88ff9ull -> 0x5f83107ff10203a9ull [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random28/1/0: boundary 0x57f3120e39e241ddull -> 0x7c85ce498057e507ull, trades 0xee17522a5f3c15dfull -> 0xe8632e16032f1923ull, final_hash 0xe2efc2ce4ee88ff9ull -> 0x5f83107ff10203a9ull [W3B void exit; W4 F08; R1-CONSOLIDATE R1]
//   Random29/0/1: boundary 0x89b631d5f5f01691ull -> 0xd6eaff478891b7daull, rows 0x167525b5e459f6a9ull -> 0xa9df1368e4aea283ull, final_hash 0xb42cb126538c6f0aull -> 0x38adbedb80d0ca20ull [W8A R4]
//   Random29/0/0: boundary 0x89b631d5f5f01691ull -> 0xd6eaff478891b7daull, final_hash 0xb42cb126538c6f0aull -> 0x38adbedb80d0ca20ull [W8A R4]
//   Random29/1/1: boundary 0x41cca15aeaf4b30dull -> 0x4d4b64bd0a7ede5cull, rows 0x5c0fe05b50ac7989ull -> 0xed3995b6f15ae5b5ull, final_hash 0xdaa6c53d3410e42full -> 0x5b7229f7447a7941ull [W8A R4]
//   Random29/1/0: boundary 0x41cca15aeaf4b30dull -> 0x4d4b64bd0a7ede5cull, final_hash 0xdaa6c53d3410e42full -> 0x5b7229f7447a7941ull [W8A R4]
//   Random30/0/1: boundary 0xe74142e41965c7f8ull -> 0xd66f88389fcd9547ull, rows 0x7d6bfad3ec602d1eull -> 0x43113d5b82059b43ull, final_hash 0x2ff813254130dde5ull -> 0x5aeb07c47b63d013ull [W8A R4]
//   Random30/0/0: boundary 0xe74142e41965c7f8ull -> 0xd66f88389fcd9547ull, final_hash 0x2ff813254130dde5ull -> 0x5aeb07c47b63d013ull [W8A R4]
//   Random30/1/1: boundary 0xffbc3c35359e842dull -> 0xe4fa3a6344099aa9ull, rows 0xa978037a0a737ed4ull -> 0xd45bcd6f2d572ec8ull, final_hash 0xb713984b2b953de4ull -> 0x8efe1379de796a86ull [W8A R4]
//   Random30/1/0: boundary 0xffbc3c35359e842dull -> 0xe4fa3a6344099aa9ull, final_hash 0xb713984b2b953de4ull -> 0x8efe1379de796a86ull [W8A R4]
//   Random31/0/1: boundary 0xc1d0985632aa85e5ull -> 0xae654f13b8fcd8e0ull, rows 0xb1ff4f1ff8ce7ff6ull -> 0xfc4e49dd5e112e39ull, trades 0xcad16841aad879ddull -> 0xaba92b6906e7cbd7ull, final_hash 0x0138efa3affc4452ull -> 0x76266a5b9ef30dd9ull, trade_count 9 -> 8 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random31/0/0: boundary 0xc1d0985632aa85e5ull -> 0xae654f13b8fcd8e0ull, trades 0xcad16841aad879ddull -> 0xaba92b6906e7cbd7ull, final_hash 0x0138efa3affc4452ull -> 0x76266a5b9ef30dd9ull, trade_count 9 -> 8 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random31/1/1: boundary 0x29c04e4a3f62fc66ull -> 0x20a319c3c35903f5ull, rows 0xd37bee2bcbd5b472ull -> 0x5b8d0644598201d6ull, trades 0xc42eba994cb3bc7full -> 0x70366bf507f34615ull, final_hash 0x3e283f49a532b649ull -> 0xcb15da47a5ac21e4ull, trade_count 9 -> 8 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random31/1/0: boundary 0x29c04e4a3f62fc66ull -> 0x20a319c3c35903f5ull, trades 0xc42eba994cb3bc7full -> 0x70366bf507f34615ull, final_hash 0x3e283f49a532b649ull -> 0xcb15da47a5ac21e4ull, trade_count 9 -> 8 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random32/0/1: boundary 0x69fb37996a1a6d8aull -> 0x7938e267e99e1ae2ull, rows 0x4eda1ad97257444eull -> 0x830f5d549f720bffull, trades 0xb5c0211fafc19569ull -> 0x28c568aab096b3f4ull, final_hash 0xf8f4a46581375bc8ull -> 0x52b7f53f1add68c3ull, trade_count 18 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random32/0/0: boundary 0x69fb37996a1a6d8aull -> 0x7938e267e99e1ae2ull, trades 0xb5c0211fafc19569ull -> 0x28c568aab096b3f4ull, final_hash 0xf8f4a46581375bc8ull -> 0x52b7f53f1add68c3ull, trade_count 18 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random32/1/1: boundary 0x6aa8d3b227f15c4cull -> 0x07895e91b01b07e9ull, rows 0xefb2e786712329f2ull -> 0x3e545e5e55b5b34aull, trades 0xb1a7a66b620c4fd5ull -> 0x31ca7f6e9e28a233ull, final_hash 0xe3b7a40e1641948dull -> 0x650e338da09e0df7ull, trade_count 19 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random32/1/0: boundary 0x6aa8d3b227f15c4cull -> 0x07895e91b01b07e9ull, trades 0xb1a7a66b620c4fd5ull -> 0x31ca7f6e9e28a233ull, final_hash 0xe3b7a40e1641948dull -> 0x650e338da09e0df7ull, trade_count 19 -> 17 [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random33/0/1: boundary 0x9651f8f876e48213ull -> 0xa6cc6efa0e6f3857ull, rows 0x70cd8d3b24d08640ull -> 0xfceb27f69369cac5ull, trades 0xb69ec34fc873583aull -> 0x011e89871f23d05bull, final_hash 0x495394a49a7d3245ull -> 0xb0153eac66d798a7ull, trade_count 13 -> 12 [W3B void exit]
//   Random33/0/0: boundary 0x9651f8f876e48213ull -> 0xa6cc6efa0e6f3857ull, trades 0xb69ec34fc873583aull -> 0x011e89871f23d05bull, final_hash 0x495394a49a7d3245ull -> 0xb0153eac66d798a7ull, trade_count 13 -> 12 [W3B void exit]
//   Random33/1/1: boundary 0x23686cd9a3fe0637ull -> 0xa8c495e9efbd8eedull, rows 0x17ecf363cd313d8aull -> 0xbfb3bb21f35e1383ull, trades 0xa51cad1078866f00ull -> 0xfde769901b66c55aull, final_hash 0xcefd187486fda5beull -> 0xd6051fe30b94c436ull, trade_count 13 -> 12 [W3B void exit]
//   Random33/1/0: boundary 0x23686cd9a3fe0637ull -> 0xa8c495e9efbd8eedull, trades 0xa51cad1078866f00ull -> 0xfde769901b66c55aull, final_hash 0xcefd187486fda5beull -> 0xd6051fe30b94c436ull, trade_count 13 -> 12 [W3B void exit]
//   Random34/0/1: boundary 0xb0d26d6ec62ee0b2ull -> 0x1e5d627e1af756e0ull, rows 0xe24b790bed6d8209ull -> 0x9f92abb6f41c803dull, final_hash 0xa8799fc8644a8be8ull -> 0x3d43f5ce9e1b1c4eull [W3B void exit; W8A R4]
//   Random34/0/0: boundary 0xb0d26d6ec62ee0b2ull -> 0x1e5d627e1af756e0ull, final_hash 0xa8799fc8644a8be8ull -> 0x3d43f5ce9e1b1c4eull [W3B void exit; W8A R4]
//   Random34/1/1: boundary 0x40ad548ed9e2d639ull -> 0x1702186e332219fdull, rows 0x2d022bb216743a64ull -> 0x9debd2a709932880ull, final_hash 0x0a4527b569ac8a10ull -> 0x83b6d02fc4870fc2ull [W3B void exit; W8A R4]
//   Random34/1/0: boundary 0x40ad548ed9e2d639ull -> 0x1702186e332219fdull, final_hash 0x0a4527b569ac8a10ull -> 0x83b6d02fc4870fc2ull [W3B void exit; W8A R4]
//   Random35/0/1: boundary 0xbdcab3fd94434657ull -> 0x93532c12dd05c8f8ull, rows 0x8f07aebde3f01772ull -> 0x470485b83257d3cbull, trades 0x834764512474d77cull -> 0x707dc61f9902c968ull, final_hash 0x4d118037ee1626adull -> 0x6aeef866f7922647ull, trade_count 24 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 M1; R1-CONSOLIDATE R1]
//   Random35/0/0: boundary 0xbdcab3fd94434657ull -> 0x93532c12dd05c8f8ull, trades 0x834764512474d77cull -> 0x707dc61f9902c968ull, final_hash 0x4d118037ee1626adull -> 0x6aeef866f7922647ull, trade_count 24 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 M1; R1-CONSOLIDATE R1]
//   Random35/1/1: boundary 0x9f158f1f03765f97ull -> 0x1f16fa70bb028179ull, rows 0x7ea6860a76f2a755ull -> 0xebced8f56faf89dcull, trades 0xce2ab725ccda6ebdull -> 0x7c4d53bac102a79eull, final_hash 0x07820fe3390f4450ull -> 0xa784e9e042779935ull, trade_count 24 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 M1; R1-CONSOLIDATE R1]
//   Random35/1/0: boundary 0x9f158f1f03765f97ull -> 0x1f16fa70bb028179ull, trades 0xce2ab725ccda6ebdull -> 0x7c4d53bac102a79eull, final_hash 0x07820fe3390f4450ull -> 0xa784e9e042779935ull, trade_count 24 -> 21 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 M1; R1-CONSOLIDATE R1]
//   Random36/0/1: boundary 0xc06367cbde7ecc9aull -> 0x5530362ed60c126dull, rows 0x9c13280fd6c4a76full -> 0x54bd05607173aa6bull, trades 0x71b837070cbf3386ull -> 0xf4c314289e107873ull, final_hash 0x4a73a58e1bf4c419ull -> 0x212db54b7b40d9baull, boundary_count 87 -> 84, trade_count 21 -> 20 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19c]
//   Random36/0/0: boundary 0xc06367cbde7ecc9aull -> 0x5530362ed60c126dull, trades 0x71b837070cbf3386ull -> 0xf4c314289e107873ull, final_hash 0x4a73a58e1bf4c419ull -> 0x212db54b7b40d9baull, boundary_count 87 -> 84, trade_count 21 -> 20 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19c]
//   Random36/1/1: boundary 0xf78394d86184426aull -> 0x10f19e1df0bfc765ull, rows 0xd52d837b120d0443ull -> 0xff9b419c51942aadull, trades 0xc91ddda9c3e46569ull -> 0x4957248d03a59eeaull, final_hash 0x1e90f705be3da39full -> 0x0ca6ed8a848b4f88ull, boundary_count 87 -> 84, trade_count 21 -> 20 [W3B F02 first id; W3B F02 ledger booking, superseded by W3B void exit; W3B void exit; W4 F08]
//   Random36/1/0: boundary 0xf78394d86184426aull -> 0x10f19e1df0bfc765ull, trades 0xc91ddda9c3e46569ull -> 0x4957248d03a59eeaull, final_hash 0x1e90f705be3da39full -> 0x0ca6ed8a848b4f88ull, boundary_count 87 -> 84, trade_count 21 -> 20 [W3B F02 first id; W3B F02 ledger booking, superseded by W3B void exit; W3B void exit; W4 F08]
//   Random37/0/1: boundary 0x8af4f686e8afd249ull -> 0x0e8497b06337b313ull, rows 0xb43a05dbbc636b7aull -> 0x1adac0628692b36cull, trades 0x52bf39ca2f2765c6ull -> 0x3698e45959c0e3faull, final_hash 0x8692adfc1cddb1c4ull -> 0x09ada14085aa6800ull, boundary_count 71 -> 68, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Random37/0/0: boundary 0x8af4f686e8afd249ull -> 0x0e8497b06337b313ull, trades 0x52bf39ca2f2765c6ull -> 0x3698e45959c0e3faull, final_hash 0x8692adfc1cddb1c4ull -> 0x09ada14085aa6800ull, boundary_count 71 -> 68, trade_count 18 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Random37/1/1: boundary 0xe82a3b0bd1861474ull -> 0x2cd9ee6e0acb218bull, rows 0x5ea014024a78fb97ull -> 0xe626fb41292b2064ull, trades 0x41de938f8a060981ull -> 0x6905921f420a2e09ull, final_hash 0x1ace37e580b56141ull -> 0xf428d94da051f1a3ull, boundary_count 70 -> 68, trade_count 17 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Random37/1/0: boundary 0xe82a3b0bd1861474ull -> 0x2cd9ee6e0acb218bull, trades 0x41de938f8a060981ull -> 0x6905921f420a2e09ull, final_hash 0x1ace37e580b56141ull -> 0xf428d94da051f1a3ull, boundary_count 70 -> 68, trade_count 17 -> 15 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; R1-CONSOLIDATE R1]
//   Random38/0/1: boundary 0xeaf05ca1aedc03d5ull -> 0x3ae43dc8cbf45c77ull, rows 0x80971876a1156ee8ull -> 0x74c616f05cd77691ull, trades 0xac12ee6aa53f424cull -> 0x54a52d324e3f9a97ull, final_hash 0x2d7719753c10f4bbull -> 0x36521d31d5e4e30aull, trade_count 25 -> 9 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W5 M2; W5 C2; W4 F08; W4 F14]
//   Random38/0/0: boundary 0xeaf05ca1aedc03d5ull -> 0x3ae43dc8cbf45c77ull, trades 0xac12ee6aa53f424cull -> 0x54a52d324e3f9a97ull, final_hash 0x2d7719753c10f4bbull -> 0x36521d31d5e4e30aull, trade_count 25 -> 9 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W5 M2; W5 C2; W4 F08; W4 F14]
//   Random38/1/1: boundary 0x8285a035265d771cull -> 0xb8987f947e11f828ull, rows 0x0d3b927724077789ull -> 0xd27af68d65e7f24aull, trades 0xc6a0970cf0716d7cull -> 0x1078dcc02e5a14b5ull, final_hash 0x09336a0556a2fbb7ull -> 0x64e1fcaebf205451ull, trade_count 25 -> 9 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W5 C2; W4 F08; W4 F14]
//   Random38/1/0: boundary 0x8285a035265d771cull -> 0xb8987f947e11f828ull, trades 0xc6a0970cf0716d7cull -> 0x1078dcc02e5a14b5ull, final_hash 0x09336a0556a2fbb7ull -> 0x64e1fcaebf205451ull, trade_count 25 -> 9 [TVDEF-DROPS R1; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W5 C2; W4 F08; W4 F14]
//   Random39/0/1: boundary 0xc989defa2d8cff00ull -> 0xe9c388052a13202aull, rows 0x31db41d49a36aaa6ull -> 0x1dbc13c6b0776cd5ull, final_hash 0xb8c88da9531702d9ull -> 0xf4d9f3205c30e58dull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random39/0/0: boundary 0xc989defa2d8cff00ull -> 0xe9c388052a13202aull, final_hash 0xb8c88da9531702d9ull -> 0xf4d9f3205c30e58dull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random39/1/1: boundary 0x588cc94ab848f7e6ull -> 0x16fc2000a3efe788ull, rows 0x3b1478373127afc0ull -> 0x5345722bb6f8f5c6ull, final_hash 0xbdab759ad2c5865cull -> 0x031d04dd65e46ae9ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random39/1/0: boundary 0x588cc94ab848f7e6ull -> 0x16fc2000a3efe788ull, final_hash 0xbdab759ad2c5865cull -> 0x031d04dd65e46ae9ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random40/0/1: boundary 0xc4f976129a95a285ull -> 0x630aca1d81d9a3d9ull, rows 0x389162a99c89a49cull -> 0x2772b62704839f14ull, trades 0x78c15a2f88a24807ull -> 0xfa904a6a264aca64ull, final_hash 0xcafbb488b92f9edaull -> 0xff8928292b458130ull [W3 F05 rule C; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random40/0/0: boundary 0xc4f976129a95a285ull -> 0x630aca1d81d9a3d9ull, trades 0x78c15a2f88a24807ull -> 0xfa904a6a264aca64ull, final_hash 0xcafbb488b92f9edaull -> 0xff8928292b458130ull [W3 F05 rule C; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random40/1/1: boundary 0x1cc6041a6a6fcdcdull -> 0x16f6d29d752b1b02ull, rows 0x33a043a5f0e45941ull -> 0x87f2102007dee2ffull, trades 0x41975079a7cc855bull -> 0x457989fe6088f21cull, final_hash 0x798fe8d7596aaa9cull -> 0xd740260ab955140cull [W3 F05 rule C; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random40/1/0: boundary 0x1cc6041a6a6fcdcdull -> 0x16f6d29d752b1b02ull, trades 0x41975079a7cc855bull -> 0x457989fe6088f21cull, final_hash 0x798fe8d7596aaa9cull -> 0xd740260ab955140cull [W3 F05 rule C; W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random41/0/1: boundary 0xb4b89e111611f4ceull -> 0x7fae0dae590a2a06ull, rows 0xea3d6d0c77bc7e76ull -> 0xeb3700f17478f99aull, trades 0xf6e95f1e1a0264bcull -> 0x9520c91295193892ull, final_hash 0x980f8a18b3d80a23ull -> 0xe1988c325c19350dull, boundary_count 51 -> 49, trade_count 6 -> 5 [W3B void exit]
//   Random41/0/0: boundary 0xb4b89e111611f4ceull -> 0x7fae0dae590a2a06ull, trades 0xf6e95f1e1a0264bcull -> 0x9520c91295193892ull, final_hash 0x980f8a18b3d80a23ull -> 0xe1988c325c19350dull, boundary_count 51 -> 49, trade_count 6 -> 5 [W3B void exit]
//   Random41/1/1: boundary 0xf15d27dad1575f3bull -> 0x7ef708ff93df2105ull, rows 0x9245b7b247af4cc1ull -> 0xca183a20221f587full, trades 0xf6e95f1e1a0264bcull -> 0x9520c91295193892ull, final_hash 0xc730d99532f512d8ull -> 0xdebdae0068274179ull, boundary_count 51 -> 49, trade_count 6 -> 5 [W3B void exit]
//   Random41/1/0: boundary 0xf15d27dad1575f3bull -> 0x7ef708ff93df2105ull, trades 0xf6e95f1e1a0264bcull -> 0x9520c91295193892ull, final_hash 0xc730d99532f512d8ull -> 0xdebdae0068274179ull, boundary_count 51 -> 49, trade_count 6 -> 5 [W3B void exit]
//   Random42/0/1: boundary 0x0da9b26d3847ab1full -> 0xd9c6b8d1a3e7f404ull, rows 0x9c9329bd9adc3676ull -> 0x7449fe1d24966dbbull, trades 0xd4d5dd88f1bc7129ull -> 0xd7697ec775faca38ull, final_hash 0x49a0634035589083ull -> 0x3938f0c23f35c481ull, trade_count 12 -> 13 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8E C1; W8A R-B]
//   Random42/0/0: boundary 0x0da9b26d3847ab1full -> 0xd9c6b8d1a3e7f404ull, trades 0xd4d5dd88f1bc7129ull -> 0xd7697ec775faca38ull, final_hash 0x49a0634035589083ull -> 0x3938f0c23f35c481ull, trade_count 12 -> 13 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8E C1; W8A R-B]
//   Random42/1/1: boundary 0xbd61639c42be9cb3ull -> 0x170c096ca2e1a5d8ull, rows 0x5d2fe8dd7d35b222ull -> 0x714318ce5a475b16ull, trades 0x292b9553961fa163ull -> 0x25bb0277fefbcdb0ull, final_hash 0xa80c78dbeddc4468ull -> 0xfe8452396cf5c313ull, trade_count 12 -> 13 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8E C1; W8A R-B]
//   Random42/1/0: boundary 0xbd61639c42be9cb3ull -> 0x170c096ca2e1a5d8ull, trades 0x292b9553961fa163ull -> 0x25bb0277fefbcdb0ull, final_hash 0xa80c78dbeddc4468ull -> 0xfe8452396cf5c313ull, trade_count 12 -> 13 [TVDEF-DROPS R2; W3B F02 first id; W3B F02 ledger booking; W3B void exit; W8E C1; W8A R-B]
//   Random43/0/1: boundary 0xc521512ba92a54c9ull -> 0x8e6bb457fef7a4c5ull, rows 0x5993bd8ceee91044ull -> 0x4274dbb74257f110ull, trades 0xbd8ba613082e0da5ull -> 0x8a290002ba9335b6ull, final_hash 0x5fbe995d73a8bff0ull -> 0x598141c24e351649ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random43/0/0: boundary 0xc521512ba92a54c9ull -> 0x8e6bb457fef7a4c5ull, trades 0xbd8ba613082e0da5ull -> 0x8a290002ba9335b6ull, final_hash 0x5fbe995d73a8bff0ull -> 0x598141c24e351649ull [W3B F02 first id; W3B F02 ledger booking; W3B void exit]
//   Random43/1/1: boundary 0xa9607e56c7e4b193ull -> 0x57615d26a78a4593ull, rows 0x941becccb8fe75ceull -> 0x951356055e6dd4d3ull, trades 0x572d3f9f9521e7caull -> 0x0c35e427d6c0e557ull, final_hash 0xfdc00d0d1ff0cbfbull -> 0x64eded952d140076ull [W3B F02 ledger booking; W3B void exit]
//   Random43/1/0: boundary 0xa9607e56c7e4b193ull -> 0x57615d26a78a4593ull, trades 0x572d3f9f9521e7caull -> 0x0c35e427d6c0e557ull, final_hash 0xfdc00d0d1ff0cbfbull -> 0x64eded952d140076ull [W3B F02 ledger booking; W3B void exit]
//   Random44/0/1: boundary 0x971e7c4a38e301ddull -> 0x3a7009cbf7950f96ull, rows 0x55249f0ae51722feull -> 0xcc18b619119c3134ull, trades 0x316199af1a335dbfull -> 0xd7933446c85fc9e2ull, final_hash 0x5a13570337a638b5ull -> 0xac6703f9b030be55ull, boundary_count 69 -> 65, trade_count 15 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19c]
//   Random44/0/0: boundary 0x971e7c4a38e301ddull -> 0x3a7009cbf7950f96ull, trades 0x316199af1a335dbfull -> 0xd7933446c85fc9e2ull, final_hash 0x5a13570337a638b5ull -> 0xac6703f9b030be55ull, boundary_count 69 -> 65, trade_count 15 -> 13 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19c]
//   Random44/1/1: boundary 0x3ee064c4f943e93aull -> 0xf26161d992b0b9d7ull, rows 0xbc62822019ded427ull -> 0x056fb98ed64a27afull, trades 0x9f0e22f8fb2632f6ull -> 0xd15149879bf25c79ull, final_hash 0xc18096028ba7be64ull -> 0x6dfe3e836bc8a2f5ull, boundary_count 69 -> 66 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random44/1/0: boundary 0x3ee064c4f943e93aull -> 0xf26161d992b0b9d7ull, trades 0x9f0e22f8fb2632f6ull -> 0xd15149879bf25c79ull, final_hash 0xc18096028ba7be64ull -> 0x6dfe3e836bc8a2f5ull, boundary_count 69 -> 66 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W4 F19a]
//   Random45/0/1: boundary 0xa155b80e37d41cf2ull -> 0xa9aede02d7738b3eull, rows 0xbacd32f5d8b94030ull -> 0xfc0f5911f30d9d12ull, trades 0xf7b0f07cda17c110ull -> 0x3b74877f071e9e8dull, final_hash 0x598c179a2d5c735cull -> 0x7929e5e00aefb02aull, boundary_count 99 -> 97, trade_count 25 -> 26 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8A R-B; R1-CONSOLIDATE R1]
//   Random45/0/0: boundary 0xa155b80e37d41cf2ull -> 0xa9aede02d7738b3eull, trades 0xf7b0f07cda17c110ull -> 0x3b74877f071e9e8dull, final_hash 0x598c179a2d5c735cull -> 0x7929e5e00aefb02aull, boundary_count 99 -> 97, trade_count 25 -> 26 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8A R-B; R1-CONSOLIDATE R1]
//   Random45/1/1: boundary 0x9644e4dd1f925cdfull -> 0xb01451bde1e6b5f2ull, rows 0x2cc38b54d184cf0aull -> 0xf4ece9e6145c366bull, trades 0x797aff1ec9239dffull -> 0x1b46de5d0b439457ull, final_hash 0x290739687f68f174ull -> 0xb59df0785bed3a18ull, boundary_count 99 -> 97, trade_count 24 -> 25 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8A R-B; R1-CONSOLIDATE R1]
//   Random45/1/0: boundary 0x9644e4dd1f925cdfull -> 0xb01451bde1e6b5f2ull, trades 0x797aff1ec9239dffull -> 0x1b46de5d0b439457ull, final_hash 0x290739687f68f174ull -> 0xb59df0785bed3a18ull, boundary_count 99 -> 97, trade_count 24 -> 25 [W3B F02 first id; W3B F02 ledger booking; W3B g1; W3B void exit; W8A R-B; R1-CONSOLIDATE R1]
//   Random46/0/1: boundary 0xa74f65268d41a1bbull -> 0x0db5fb4f84dc8c3aull, rows 0xfc4e6864d98d62c0ull -> 0x639c991bae48e61cull, final_hash 0x7097cd184da8a4dcull -> 0x2f60e2405e5c723full [W3B void exit; W8A R4]
//   Random46/0/0: boundary 0xa74f65268d41a1bbull -> 0x0db5fb4f84dc8c3aull, final_hash 0x7097cd184da8a4dcull -> 0x2f60e2405e5c723full [W3B void exit; W8A R4]
//   Random46/1/1: boundary 0xb1406e1f21710782ull -> 0xc0572ab1c2b3b3ddull, rows 0xe0b910f752cbc3adull -> 0x9ebe80a74159857cull, final_hash 0x2539296694529005ull -> 0x671d14ca701f5df6ull [W3B void exit; W8A R4]
//   Random46/1/0: boundary 0xb1406e1f21710782ull -> 0xc0572ab1c2b3b3ddull, final_hash 0x2539296694529005ull -> 0x671d14ca701f5df6ull [W3B void exit; W8A R4]
//   Random47/0/1: boundary 0x214dc1308457a01aull -> 0x23bb0900769c951dull, rows 0xe293c7196f5c9f95ull -> 0x1c9ae7de7a2c8332ull, trades 0x072cedccf12d6a31ull -> 0x522497c980811fd9ull, final_hash 0x8176d644a621a19eull -> 0x959c68a6579a5c69ull [W3B void exit]
//   Random47/0/0: boundary 0x214dc1308457a01aull -> 0x23bb0900769c951dull, trades 0x072cedccf12d6a31ull -> 0x522497c980811fd9ull, final_hash 0x8176d644a621a19eull -> 0x959c68a6579a5c69ull [W3B void exit]
//   Random47/1/1: boundary 0xfe949f5ba003397dull -> 0xa981a443d153dba3ull, rows 0xe112a9940c547399ull -> 0xc1d3e14bba2f6ca2ull, trades 0x33811b67f07874f3ull -> 0xd71728e8746a5845ull, final_hash 0x9ee620e1bf252639ull -> 0x559e4d89c592a7d1ull [W3B void exit]
//   Random47/1/0: boundary 0xfe949f5ba003397dull -> 0xa981a443d153dba3ull, trades 0x33811b67f07874f3ull -> 0xd71728e8746a5845ull, final_hash 0x9ee620e1bf252639ull -> 0x559e4d89c592a7d1ull [W3B void exit]
//   Random48/0/1: boundary 0x21c0bf9ae910d3acull -> 0x61058fc7c0ec1a28ull, rows 0xe2d98f0ffb5c1b96ull -> 0xa10d595a24d1c087ull, trades 0xda74ceb1a9e7d904ull -> 0x935393ec134d3933ull, final_hash 0x1e560afd06471537ull -> 0x41e9f2a144887b14ull, trade_count 8 -> 7 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R2]
//   Random48/0/0: boundary 0x21c0bf9ae910d3acull -> 0x61058fc7c0ec1a28ull, trades 0xda74ceb1a9e7d904ull -> 0x935393ec134d3933ull, final_hash 0x1e560afd06471537ull -> 0x41e9f2a144887b14ull, trade_count 8 -> 7 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W8A R2]
//   Random48/1/1: boundary 0x4fd90c8ca1025428ull -> 0x1495a6b529cfcd63ull, rows 0x7706d5e9ebfd9226ull -> 0x54746877dcc8bea2ull, trades 0x0876fbb01d747e2dull -> 0x5386898595fcb912ull, final_hash 0xee01efa6d7b40515ull -> 0x09e8b8606f92c5b5ull, trade_count 8 -> 7 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W5 C1; W4 F08; W8A R2]
//   Random48/1/0: boundary 0x4fd90c8ca1025428ull -> 0x1495a6b529cfcd63ull, trades 0x0876fbb01d747e2dull -> 0x5386898595fcb912ull, final_hash 0xee01efa6d7b40515ull -> 0x09e8b8606f92c5b5ull, trade_count 8 -> 7 [W3B F02 first id; W3B F02 ledger booking; W3B void exit; W4 F08; W8A R2]
// Admission and margin corrections re-harvested it once on the integrated tree (integrated order and margin rules 4efcb8c5 and
// Admission and margin corrections' ten commits) with PINEFORGE_QUIET_BAR_HARVEST; the same harvest against
// Integrated order and margin rules reproduces every old row. 26 of 276 runs move, each marked with the
// commit(s) at whose boundary it moved (a harvest at every commit): only the
// picked W5B-ENG-MARGIN-RESIDUAL rules SB and PC move any; CA, PA, SZ, FU,
// MS, SS, OU and OF move none. The rules are TradingView's (their lanes'
// tests/fixtures tapes):
//   CloseOrders/0/1: rows 0xe6ad79a7e9fad579ull -> 0x6afa6d0d92dbbd5bull [W5B PC]
//   CloseOrders/1/1: rows 0xc0c9c380b8d2c546ull -> 0xe8a3b469eb54c2c5ull [W5B PC]
//   Random08/1/1: boundary 0x5c65b6eaad7034c5ull -> 0x3c4f2aa9834d7c3dull, rows 0x51bf07a4a66e31a1ull -> 0xa77ade66b2b9b612ull, trades 0x071e4e261711abeeull -> 0x9318fb890727b7eaull, final_hash 0x8eb670e9d6661682ull -> 0x7d3886c233269af9ull, boundary_count 95 -> 94, trade_count 26 -> 25 [W5B SB]
//   Random08/1/0: boundary 0x5c65b6eaad7034c5ull -> 0x3c4f2aa9834d7c3dull, trades 0x071e4e261711abeeull -> 0x9318fb890727b7eaull, final_hash 0x8eb670e9d6661682ull -> 0x7d3886c233269af9ull, boundary_count 95 -> 94, trade_count 26 -> 25 [W5B SB]
//   Random14/0/1: rows 0x419caa2f1494ac0aull -> 0x180ca42c3e610d01ull [W5B PC]
//   Random14/1/1: rows 0x281d0596aee9b7e0ull -> 0xfd29f8252edce4edull [W5B PC]
//   Random16/0/1: boundary 0x586e2a0af3b884eeull -> 0x9443463c4ce11014ull, rows 0x487f8658f4ce0da9ull -> 0xf8517013485b3f4dull, trades 0xbb86ab41adee8d23ull -> 0x894ec2a3cafc14c8ull, final_hash 0x3d540c1799b82d36ull -> 0xa632bad9177f6447ull, trade_count 15 -> 14 [W5B SB; W5B PC]
//   Random16/0/0: boundary 0x586e2a0af3b884eeull -> 0x9443463c4ce11014ull, trades 0xbb86ab41adee8d23ull -> 0x894ec2a3cafc14c8ull, final_hash 0x3d540c1799b82d36ull -> 0xa632bad9177f6447ull, trade_count 15 -> 14 [W5B SB]
//   Random16/1/1: boundary 0x09fefcd04a59b9ceull -> 0xfbc1982865dc4bf2ull, rows 0xbe70fa5a6c43d5cdull -> 0x69ddeb53e5249c41ull, trades 0x5f87751701a631a7ull -> 0xe0b0e7cbf08a5214ull, final_hash 0xa979bdea5746599bull -> 0x3bb26d3efd6a0234ull, trade_count 15 -> 14 [W5B SB; W5B PC]
//   Random16/1/0: boundary 0x09fefcd04a59b9ceull -> 0xfbc1982865dc4bf2ull, trades 0x5f87751701a631a7ull -> 0xe0b0e7cbf08a5214ull, final_hash 0xa979bdea5746599bull -> 0x3bb26d3efd6a0234ull, trade_count 15 -> 14 [W5B SB]
//   Random26/0/1: boundary 0x745f6d660f0ff7c1ull -> 0x8add97bc79f4eed8ull, rows 0x3fe4ca9a714df290ull -> 0x76089d2a60f2b03bull, trades 0x44110f44174fa225ull -> 0x5a3b59068266bdaeull, final_hash 0x7400318cf813e724ull -> 0xe60d1a08ab2e3e6full, trade_count 11 -> 10 [W5B SB]
//   Random26/0/0: boundary 0x745f6d660f0ff7c1ull -> 0x8add97bc79f4eed8ull, trades 0x44110f44174fa225ull -> 0x5a3b59068266bdaeull, final_hash 0x7400318cf813e724ull -> 0xe60d1a08ab2e3e6full, trade_count 11 -> 10 [W5B SB]
//   Random26/1/1: boundary 0x27527ee4f99b804dull -> 0xcc3bc197c790f005ull, rows 0xd7d832758f013ec4ull -> 0x33cb5420c38eaa7dull, trades 0x7762169e1cd29d9full -> 0xe765763e4be6d1b7ull, final_hash 0x89642d94f10f9107ull -> 0xddd2f53991df857aull, trade_count 12 -> 11 [W5B SB]
//   Random26/1/0: boundary 0x27527ee4f99b804dull -> 0xcc3bc197c790f005ull, trades 0x7762169e1cd29d9full -> 0xe765763e4be6d1b7ull, final_hash 0x89642d94f10f9107ull -> 0xddd2f53991df857aull, trade_count 12 -> 11 [W5B SB]
//   Random28/0/1: boundary 0x6a15e4675c7e99a1ull -> 0x51b4ca4263f3d628ull, rows 0x3530ef3b232b11e4ull -> 0xf6099194c8e66357ull [W5B PC]
//   Random28/0/0: boundary 0x6a15e4675c7e99a1ull -> 0x51b4ca4263f3d628ull [W5B PC]
//   Random28/1/1: boundary 0x7c85ce498057e507ull -> 0xc43bc41443863b0dull, rows 0xd3dd35946efd7377ull -> 0xe0dbf72894e9d6adull [W5B PC]
//   Random28/1/0: boundary 0x7c85ce498057e507ull -> 0xc43bc41443863b0dull [W5B PC]
//   Random31/0/1: boundary 0xae654f13b8fcd8e0ull -> 0xa5c29650fe4d117full, rows 0xfc4e49dd5e112e39ull -> 0xb4e024403850088cull, trades 0xaba92b6906e7cbd7ull -> 0x101e40b9d91b7277ull, final_hash 0x76266a5b9ef30dd9ull -> 0x262f8705e1e7372eull, trade_count 8 -> 7 [W5B SB]
//   Random31/0/0: boundary 0xae654f13b8fcd8e0ull -> 0xa5c29650fe4d117full, trades 0xaba92b6906e7cbd7ull -> 0x101e40b9d91b7277ull, final_hash 0x76266a5b9ef30dd9ull -> 0x262f8705e1e7372eull, trade_count 8 -> 7 [W5B SB]
//   Random31/1/1: boundary 0x20a319c3c35903f5ull -> 0x7e35382dbbbad5f5ull, rows 0x5b8d0644598201d6ull -> 0x2c33aa8444715ca0ull, trades 0x70366bf507f34615ull -> 0x2a8f80e16d64b4eeull, final_hash 0xcb15da47a5ac21e4ull -> 0x3c874ea38a77d698ull, trade_count 8 -> 7 [W5B SB]
//   Random31/1/0: boundary 0x20a319c3c35903f5ull -> 0x7e35382dbbbad5f5ull, trades 0x70366bf507f34615ull -> 0x2a8f80e16d64b4eeull, final_hash 0xcb15da47a5ac21e4ull -> 0x3c874ea38a77d698ull, trade_count 8 -> 7 [W5B SB]
//   Random44/0/1: boundary 0x3a7009cbf7950f96ull -> 0x732debc0dd6f7cd7ull, rows 0xcc18b619119c3134ull -> 0xd287096c7a061725ull, trades 0xd7933446c85fc9e2ull -> 0x01cadf1a08d256deull, final_hash 0xac6703f9b030be55ull -> 0xc64966b83e7cef78ull [W5B SB]
//   Random44/0/0: boundary 0x3a7009cbf7950f96ull -> 0x732debc0dd6f7cd7ull, trades 0xd7933446c85fc9e2ull -> 0x01cadf1a08d256deull, final_hash 0xac6703f9b030be55ull -> 0xc64966b83e7cef78ull [W5B SB]
//   Random44/1/1: boundary 0xf26161d992b0b9d7ull -> 0xe4b01bfef621cc40ull, rows 0x056fb98ed64a27afull -> 0x12aff34f2be5d18cull, trades 0xd15149879bf25c79ull -> 0x346e57041dd6b6cdull, final_hash 0x6dfe3e836bc8a2f5ull -> 0xc8470526b19e84d5ull, boundary_count 66 -> 65, trade_count 15 -> 14 [W5B SB]
//   Random44/1/0: boundary 0xf26161d992b0b9d7ull -> 0xe4b01bfef621cc40ull, trades 0xd15149879bf25c79ull -> 0x346e57041dd6b6cdull, final_hash 0x6dfe3e836bc8a2f5ull -> 0xc8470526b19e84d5ull, boundary_count 66 -> 65, trade_count 15 -> 14 [W5B SB]
// Later order and timing integration re-harvested it once on the integrated tree (main 74491fa1, with
// ten diagnostic commits, eleven time and color commits, and the integration's own
// three commits, lane W12-ENG-TIME's thirteen and lane W13-ENG-MARGIN-OPP's
// four) with PINEFORGE_QUIET_BAR_HARVEST; the same harvest against
// main reproduces every old row. 4 of 276 runs move, and a harvest at each side
// of the W10 CAP-ON pick places all four there: the tree just before it
// reproduces main's rows, the tree at it already has the head's. They are the one
// scenario that sets a positive max_intraday_filled_orders, whose source
// statement now turns on the Pine cap switches it does not declare
// (tests/fixtures/intraday_cap_tv); the lane's own harvest on its tree gave
// the same values:
//   IntradayCapDeferred/0/1: boundary 0xde19edf4087b930dull -> 0x56c52ed78e3bf64eull, rows 0x560de539b138ea41ull -> 0xccd84788a40fdeaaull, final_hash 0x7730e7fe703663edull -> 0x30cddb814e876d43ull [W10 CAP-ON]
//   IntradayCapDeferred/0/0: boundary 0xde19edf4087b930dull -> 0x56c52ed78e3bf64eull, final_hash 0x7730e7fe703663edull -> 0x30cddb814e876d43ull [W10 CAP-ON]
//   IntradayCapDeferred/1/1: boundary 0x293bdcc491ae22d7ull -> 0x425990cfcb5d5162ull, rows 0xd165d92830916a1cull -> 0x35e7cf4c3a06c2cfull, final_hash 0x7ba4fe8defa15d4aull -> 0x782c119eeff543e4ull [W10 CAP-ON]
//   IntradayCapDeferred/1/0: boundary 0x293bdcc491ae22d7ull -> 0x425990cfcb5d5162ull, final_hash 0x7ba4fe8defa15d4aull -> 0x782c119eeff543e4ull [W10 CAP-ON]
// Lane TAIL-D re-harvested it once on its tree (8988faff and the lane's ten
// rule commits) with PINEFORGE_QUIET_BAR_HARVEST; the same harvest against
// 8988faff reproduces every old row. 40 of 276 runs move, and a harvest after
// each rule commit places each move at the commits named in brackets: FP17
// (an exit limit the recalculation of an entry's open fill places at or
// through the open print fills there, tests/fixtures/coof_open_limit) and X1
// (a strategy.exit call that names a level withdraws the price leg it leaves
// na, tests/fixtures/exit_reissue_na). No other rule moves a run:
//   Random02/0/1: boundary 0x110e0c47b38884fdull -> 0xbc3d35821c7f0340ull, rows 0xedcdbd9e14af6a21ull -> 0x6de37f7191594538ull, trades 0x7a3972561c477964ull -> 0x81aa2a130803e2efull, final_hash 0x39b31da3cd2bb72cull -> 0x55cb3a23ce562e01ull [TAIL-D FP17]
//   Random02/0/0: boundary 0x110e0c47b38884fdull -> 0xbc3d35821c7f0340ull, trades 0x7a3972561c477964ull -> 0x81aa2a130803e2efull, final_hash 0x39b31da3cd2bb72cull -> 0x55cb3a23ce562e01ull [TAIL-D FP17]
//   Random08/0/1: boundary 0xd8361e46c395ccb5ull -> 0xd37ef6cf9b7af14full, rows 0x5aa540a27984a70aull -> 0x42be52c508c5526bull, trades 0xe67dcbbac61f0c9full -> 0x2b85135e59cd2071ull, final_hash 0x818b37eba85784f1ull -> 0x8a24a317e5cc18bdull, boundary_count 95 -> 94 [TAIL-D FP17]
//   Random08/0/0: boundary 0xd8361e46c395ccb5ull -> 0xd37ef6cf9b7af14full, trades 0xe67dcbbac61f0c9full -> 0x2b85135e59cd2071ull, final_hash 0x818b37eba85784f1ull -> 0x8a24a317e5cc18bdull, boundary_count 95 -> 94 [TAIL-D FP17]
//   Random18/0/1: boundary 0x46c44a4b3f43d1f1ull -> 0x5fc781164fdbdbf7ull, rows 0x162fb95afde1b922ull -> 0xdffa80df9044f33bull, final_hash 0x65cc4963fe02e966ull -> 0xfe3755cafa818de6ull [TAIL-D FP17]
//   Random18/0/0: boundary 0x46c44a4b3f43d1f1ull -> 0x5fc781164fdbdbf7ull, final_hash 0x65cc4963fe02e966ull -> 0xfe3755cafa818de6ull [TAIL-D FP17]
//   Random25/0/1: boundary 0x871b48a97b54a1a7ull -> 0x07e6b9cb40382412ull, rows 0xf85a29bfb38c03dfull -> 0x67ef493ae25a3a47ull [TAIL-D X1]
//   Random25/0/0: boundary 0x871b48a97b54a1a7ull -> 0x07e6b9cb40382412ull [TAIL-D X1]
//   Random25/1/1: boundary 0xa177541d9a0b1c6full -> 0x23144355d1df6f60ull, rows 0xc3a837662f5bbacdull -> 0xb2174560120a3ec8ull [TAIL-D X1]
//   Random25/1/0: boundary 0xa177541d9a0b1c6full -> 0x23144355d1df6f60ull [TAIL-D X1]
//   Random31/0/1: boundary 0xa5c29650fe4d117full -> 0x94c6de025e8104bbull, rows 0xb4e024403850088cull -> 0x5990d1ebd754a80full, final_hash 0x262f8705e1e7372eull -> 0x12810545107c706bull [TAIL-D X1]
//   Random31/0/0: boundary 0xa5c29650fe4d117full -> 0x94c6de025e8104bbull, final_hash 0x262f8705e1e7372eull -> 0x12810545107c706bull [TAIL-D X1]
//   Random31/1/1: boundary 0x7e35382dbbbad5f5ull -> 0x17ef40f8ddd917b7ull, rows 0x2c33aa8444715ca0ull -> 0xe21f59451f2cf451ull, final_hash 0x3c874ea38a77d698ull -> 0x2c1e6a83a85b8cdbull [TAIL-D X1]
//   Random31/1/0: boundary 0x7e35382dbbbad5f5ull -> 0x17ef40f8ddd917b7ull, final_hash 0x3c874ea38a77d698ull -> 0x2c1e6a83a85b8cdbull [TAIL-D X1]
//   Random33/0/1: boundary 0xa6cc6efa0e6f3857ull -> 0xe3c91c1fe2e77f66ull, rows 0xfceb27f69369cac5ull -> 0x8ed11649e8ee34b0ull, final_hash 0xb0153eac66d798a7ull -> 0x58a3655fa601d4a7ull [TAIL-D X1]
//   Random33/0/0: boundary 0xa6cc6efa0e6f3857ull -> 0xe3c91c1fe2e77f66ull, final_hash 0xb0153eac66d798a7ull -> 0x58a3655fa601d4a7ull [TAIL-D X1]
//   Random33/1/1: boundary 0xa8c495e9efbd8eedull -> 0x3ae199c5f1e09198ull, rows 0xbfb3bb21f35e1383ull -> 0xeb34af0b85087c6full, final_hash 0xd6051fe30b94c436ull -> 0x5537a57c513e7f17ull [TAIL-D X1]
//   Random33/1/0: boundary 0xa8c495e9efbd8eedull -> 0x3ae199c5f1e09198ull, final_hash 0xd6051fe30b94c436ull -> 0x5537a57c513e7f17ull [TAIL-D X1]
//   Random38/0/1: boundary 0x3ae43dc8cbf45c77ull -> 0x7a72e075d0bcf84full, rows 0x74c616f05cd77691ull -> 0x8fb7a63eda294548ull, final_hash 0x36521d31d5e4e30aull -> 0x536763f10d3d8e4bull [TAIL-D X1]
//   Random38/0/0: boundary 0x3ae43dc8cbf45c77ull -> 0x7a72e075d0bcf84full, final_hash 0x36521d31d5e4e30aull -> 0x536763f10d3d8e4bull [TAIL-D X1]
//   Random38/1/1: boundary 0xb8987f947e11f828ull -> 0xeb586814ea3635e5ull, rows 0xd27af68d65e7f24aull -> 0x7cf6f74496bcc8cfull, final_hash 0x64e1fcaebf205451ull -> 0x09474c55e153dae8ull [TAIL-D X1]
//   Random38/1/0: boundary 0xb8987f947e11f828ull -> 0xeb586814ea3635e5ull, final_hash 0x64e1fcaebf205451ull -> 0x09474c55e153dae8ull [TAIL-D X1]
//   Random40/0/1: boundary 0x630aca1d81d9a3d9ull -> 0x82056ea3cd14b091ull, rows 0x2772b62704839f14ull -> 0xac6675ee324c1a9dull [TAIL-D X1]
//   Random40/0/0: boundary 0x630aca1d81d9a3d9ull -> 0x82056ea3cd14b091ull [TAIL-D X1]
//   Random40/1/1: boundary 0x16f6d29d752b1b02ull -> 0xea2aea67bd36b8feull, rows 0x87f2102007dee2ffull -> 0x583d751d33738ce3ull [TAIL-D X1]
//   Random40/1/0: boundary 0x16f6d29d752b1b02ull -> 0xea2aea67bd36b8feull [TAIL-D X1]
//   Random42/0/1: boundary 0xd9c6b8d1a3e7f404ull -> 0x1c36c6f9257072d0ull, rows 0x7449fe1d24966dbbull -> 0xccc61f07165cc2bbull [TAIL-D X1]
//   Random42/0/0: boundary 0xd9c6b8d1a3e7f404ull -> 0x1c36c6f9257072d0ull [TAIL-D X1]
//   Random42/1/1: boundary 0x170c096ca2e1a5d8ull -> 0xcc5a06dab05745c3ull, rows 0x714318ce5a475b16ull -> 0x279b780c0333235dull [TAIL-D X1]
//   Random42/1/0: boundary 0x170c096ca2e1a5d8ull -> 0xcc5a06dab05745c3ull [TAIL-D X1]
//   Random43/0/1: boundary 0x8e6bb457fef7a4c5ull -> 0x3230c4ca9a85bc81ull, rows 0x4274dbb74257f110ull -> 0x2c12e4a2a8a73638ull [TAIL-D X1]
//   Random43/0/0: boundary 0x8e6bb457fef7a4c5ull -> 0x3230c4ca9a85bc81ull [TAIL-D X1]
//   Random43/1/1: boundary 0x57615d26a78a4593ull -> 0xea6a2ed66ea0e0adull, rows 0x951356055e6dd4d3ull -> 0xa419d78c390bc110ull [TAIL-D X1]
//   Random43/1/0: boundary 0x57615d26a78a4593ull -> 0xea6a2ed66ea0e0adull [TAIL-D X1]
//   Random44/0/1: boundary 0x732debc0dd6f7cd7ull -> 0xb735db6aedc64d97ull, rows 0xd287096c7a061725ull -> 0x8e28c384e22ee775ull, trades 0x01cadf1a08d256deull -> 0x4398ebf224294454ull, final_hash 0xc64966b83e7cef78ull -> 0xdafe4531c6bb91c6ull [TAIL-D FP17]
//   Random44/0/0: boundary 0x732debc0dd6f7cd7ull -> 0xb735db6aedc64d97ull, trades 0x01cadf1a08d256deull -> 0x4398ebf224294454ull, final_hash 0xc64966b83e7cef78ull -> 0xdafe4531c6bb91c6ull [TAIL-D FP17]
//   Random45/0/1: boundary 0xa9aede02d7738b3eull -> 0x539e45fa8be150efull, rows 0xfc0f5911f30d9d12ull -> 0x877dfd1bbe564c03ull, final_hash 0x7929e5e00aefb02aull -> 0xec3d2f5ee99b238full [TAIL-D FP17, X1]
//   Random45/0/0: boundary 0xa9aede02d7738b3eull -> 0x539e45fa8be150efull, final_hash 0x7929e5e00aefb02aull -> 0xec3d2f5ee99b238full [TAIL-D FP17, X1]
//   Random45/1/1: boundary 0xb01451bde1e6b5f2ull -> 0xe76d1aa822a400efull, rows 0xf4ece9e6145c366bull -> 0x13464fddaa283992ull, trades 0x1b46de5d0b439457ull -> 0x4b078e8cd5d0038bull, final_hash 0xb59df0785bed3a18ull -> 0x793b98d2fd6175daull [TAIL-D X1]
//   Random45/1/0: boundary 0xb01451bde1e6b5f2ull -> 0xe76d1aa822a400efull, trades 0x1b46de5d0b439457ull -> 0x4b078e8cd5d0038bull, final_hash 0xb59df0785bed3a18ull -> 0x793b98d2fd6175daull [TAIL-D X1]
// Lane TAIL-H re-harvested it once on its tree (engine 9e6196ca and the
// lane's commits) with PINEFORGE_QUIET_BAR_HARVEST: the harvest on the lane's rule-PS commit
// reproduces every old value and the one on its rule-PK commit every new
// one, so each move is rule PK's (a margin call hands the position it leaves
// to the exits in their queue order again, tests/fixtures/exit_reservation);
// the trade digests, finals and counts do not move:
//   MarginCalls/0/1: boundary 0x7685d0a40457d46full -> 0x005d6993f2b1c2deull, rows 0xaafecdc80e0c12a1ull -> 0x3210e1484b83ce34ull [TAIL-H PK]
//   MarginCalls/0/0: boundary 0x7685d0a40457d46full -> 0x005d6993f2b1c2deull [TAIL-H PK]
// Fill and close-pass corrections re-harvested it once on its tree (the exit correction's
// rule applied to order and timing integration 8988faff, then the six fill and close rules) with
// PINEFORGE_QUIET_BAR_HARVEST; the same harvest against 8988faff reproduces
// every old row. 8 of 276 runs move, each marked with the commit at whose
// boundary it moved (a harvest at every commit; W8E's rule A and TAIL-C's
// magnifier, admission and infinite-quantity rules move none; W2 = the refill
// after a fill forced onto a leg's end, OPEN = the exit stop born through by a
// later open fill, POOC = the close pass's priced adds):
//   CloseOrders/0/1: boundary 0x184e8d327c5e2707ull -> 0xd105d5bf8915b2ceull, rows 0x6afa6d0d92dbbd5bull -> 0x31daa635496f2629ull, trades 0x18d35429ed7abeedull -> 0x61426583c5cf1a23ull, final_hash 0xf3223f1237a95489ull -> 0xcd9095a392afa563ull [TAIL-C POOC]
//   CloseOrders/0/0: boundary 0x184e8d327c5e2707ull -> 0xd105d5bf8915b2ceull, trades 0x18d35429ed7abeedull -> 0x61426583c5cf1a23ull, final_hash 0xf3223f1237a95489ull -> 0xcd9095a392afa563ull [TAIL-C POOC]
//   CloseOrders/1/1: boundary 0xb4e85bb5577186c9ull -> 0xfa10291c03058ad9ull, rows 0xe8a3b469eb54c2c5ull -> 0x44a8a845fb940d81ull, trades 0x30b8367772531729ull -> 0x30d51e9c8069ca8full, final_hash 0xb29e5a815acd8d0dull -> 0xaee588c13e83753bull [TAIL-C POOC]
//   CloseOrders/1/0: boundary 0xb4e85bb5577186c9ull -> 0xfa10291c03058ad9ull, trades 0x30b8367772531729ull -> 0x30d51e9c8069ca8full, final_hash 0xb29e5a815acd8d0dull -> 0xaee588c13e83753bull [TAIL-C POOC]
//   Random44/0/1: boundary 0x732debc0dd6f7cd7ull -> 0xa4d4997f7052067dull, rows 0xd287096c7a061725ull -> 0x87496f5cfd981becull, final_hash 0xc64966b83e7cef78ull -> 0x154f1fc08ce219c7ull [TAIL-C OPEN]
//   Random44/0/0: boundary 0x732debc0dd6f7cd7ull -> 0xa4d4997f7052067dull, final_hash 0xc64966b83e7cef78ull -> 0x154f1fc08ce219c7ull [TAIL-C OPEN]
//   Random45/0/1: boundary 0xa9aede02d7738b3eull -> 0x3c00afd78b2f850cull, rows 0xfc0f5911f30d9d12ull -> 0x622fccbecc7365a7ull, trades 0x3b74877f071e9e8dull -> 0x9e927212c83cadc5ull, final_hash 0x7929e5e00aefb02aull -> 0x805d6b921dffe691ull, boundary_count 97 -> 95, trade_count 26 -> 25 [TAIL-C OPEN]
//   Random45/0/0: boundary 0xa9aede02d7738b3eull -> 0x3c00afd78b2f850cull, trades 0x3b74877f071e9e8dull -> 0x9e927212c83cadc5ull, final_hash 0x7929e5e00aefb02aull -> 0x805d6b921dffe691ull, boundary_count 97 -> 95, trade_count 26 -> 25 [TAIL-C OPEN]
// Combined fill and margin integration harvested it once more on the integrated tree (engine main 7239ab37
// with lanes TAIL-A, TAIL-B, TAIL-G, TAIL-D, TAIL-H, TAIL-E and TAIL-C picked,
// in that order) and at each lane boundary of that history. main reproduces
// every old row; each row above moves at its own lane's picks and equals
// that lane's value (40 at TAIL-D's, 2 at TAIL-H's rule PK, 8 at TAIL-C's);
// TAIL-A, TAIL-B, TAIL-G, TAIL-H's rule PS, TAIL-E and TAIL-C's
// infinite-quantity rule move none. Four runs move at both TAIL-D's and
// TAIL-C's picks; with both lanes' rules in one run each is neither lane's
// value (main -> the integrated tree):
//   Random44/0/1: boundary 0x732debc0dd6f7cd7ull -> 0x6c0411f1f58edd3dull, rows 0xd287096c7a061725ull -> 0x2d81b13530f2e468ull, trades 0x01cadf1a08d256deull -> 0x4398ebf224294454ull, final_hash 0xc64966b83e7cef78ull -> 0x58aa329b6e21b01aull [TAIL-D then TAIL-C]
//   Random44/0/0: boundary 0x732debc0dd6f7cd7ull -> 0x6c0411f1f58edd3dull, trades 0x01cadf1a08d256deull -> 0x4398ebf224294454ull, final_hash 0xc64966b83e7cef78ull -> 0x58aa329b6e21b01aull [TAIL-D then TAIL-C]
//   Random45/0/1: boundary 0xa9aede02d7738b3eull -> 0x2bcba0ebccc11c6full, rows 0xfc0f5911f30d9d12ull -> 0x2b431fb4e22ef313ull, trades 0x3b74877f071e9e8dull -> 0x9e927212c83cadc5ull, final_hash 0x7929e5e00aefb02aull -> 0x1acb90ed825ee455ull, bar count 97 -> 95, boundary count 26 -> 25 [TAIL-D then TAIL-C]
//   Random45/0/0: boundary 0xa9aede02d7738b3eull -> 0x2bcba0ebccc11c6full, trades 0x3b74877f071e9e8dull -> 0x9e927212c83cadc5ull, final_hash 0x7929e5e00aefb02aull -> 0x1acb90ed825ee455ull, bar count 97 -> 95, boundary count 26 -> 25 [TAIL-D then TAIL-C]
// expectation corrected Random37/0/1: boundary 0x0e8497b06337b313 -> 0x30f7b45c06e02747,
// rows 0x1adac0628692b36c -> 0xf8824766258a7c0a, trades 0x3698e45959c0e3fa -> 0xd8069e61ccd6cf22,
// final_hash 0x09ada14085aa6800 -> 0x42a2b41cd76e3600; Random37/0/0 changes the same
// boundary, trades and final_hash, because the opening callback close uses the raw
// opening print before its own slippage, not the slipped entry execution price.
// TradingView's coof_close_slippage tape books the short's buy-close at 5912.50
// rather than 5912.25; coof_open_limit/td-fp17-coof-open proves the same projection
// for default non-immediate single-cohort closes, LC 499555 and SD 503600 ticks.
// coof_close_slippage/partial independently proves the 50% non-immediate close:
// TradingView books 24977.80 from raw open 24977.85, not slipped entry 24977.90.
// Random45/0/1 and Random45/0/0 retain the original baseline pins: the corrected
// non-immediate projection is not applied across distinct entry cohorts.
// Opening-stop shape audit, both recording modes on the ordinary path:
// Random08/0/{1,0}: short, slippage 0; stop 92, callback 93.75, limit 98.
// Random18/0/{1,0}: short, slippage 0; stop 98, callback 98.5, limit 101.5.
// Random44/0/{1,0}: short, slippage 0; stop/callback 91.75/94.5 and 80.75/82.25.
// These margin-backed bracket shapes keep the baseline digits. The independent
// coof_marketable_stop and carried tapes cover margin-free, unslipped shorts;
// the new activation and Market conversion are narrowed to that taped scope.
// Random08/1/{1,0} and Random44/1/{1,0} also retain baseline digits: first_open_fill
// requires the same ordinary (!spec || spec->intrabar.is_none()) path as conversion.
// expectation corrected (global exit children, 186 of 276 runs), because the source adapter's state now folds TradingView's entry-id table once it holds two entry ids or its peak passes 13 keys (TradingView's global exit children, pineforge-source-adapter/v4). Only Random28
// with the magnifier off moves its trades: its one same-bar trade A->X, a named
// stop already through when its limit entry fills, now fills at that entry's
// fill (105.5) instead of the stop level the bar crossed before the entry
// (102.25), as the pin's eth-member and eth-fresh tapes show
// (tests/fixtures/global_exit_children); no other run's trades move. Harvested
// with -DPINEFORGE_QUIET_BAR_HARVEST against main 700c5d24 (every old row
// reproduced) and this tree:
//   MarginCalls/0/1: boundary 0x005d6993f2b1c2deull -> 0x4bcea4f978d972aaull, rows 0x3210e1484b83ce34ull -> 0x9d9041a1674393c2ull, final_hash 0xd58658d95c54acbeull -> 0x717e3f9c839a052bull
//   MarginCalls/0/0: boundary 0x005d6993f2b1c2deull -> 0x4bcea4f978d972aaull, final_hash 0xd58658d95c54acbeull -> 0x717e3f9c839a052bull
//   MarginCalls/1/1: boundary 0x548dd443b38f74b0ull -> 0x3df3de80db85db62ull, rows 0xfdd852b37b07d408ull -> 0xf8701e62a6ccc2abull, final_hash 0x76f99b20ecd7e68cull -> 0x8ff634900f7f4491ull
//   MarginCalls/1/0: boundary 0x548dd443b38f74b0ull -> 0x3df3de80db85db62ull, final_hash 0x76f99b20ecd7e68cull -> 0x8ff634900f7f4491ull
//   CalcOnFills/0/1: boundary 0xfc8d0fb60bd5bfaaull -> 0xd72b0332fd230d12ull, rows 0x48055db8ef32071cull -> 0xccaa3a371697d096ull, final_hash 0xeef2208a06cbc6f1ull -> 0x782b53f3b9208eadull
//   CalcOnFills/0/0: boundary 0xfc8d0fb60bd5bfaaull -> 0xd72b0332fd230d12ull, final_hash 0xeef2208a06cbc6f1ull -> 0x782b53f3b9208eadull
//   CalcOnFills/1/1: boundary 0x64b0e03ae12cf797ull -> 0x4c36d59260cff1e8ull, rows 0x087cb3f69b4b45b9ull -> 0xc4db4870b394f199ull, final_hash 0x1e6e74d40df79e1eull -> 0x6372d23bba8999b2ull
//   CalcOnFills/1/0: boundary 0x64b0e03ae12cf797ull -> 0x4c36d59260cff1e8ull, final_hash 0x1e6e74d40df79e1eull -> 0x6372d23bba8999b2ull
//   CloseOrders/0/1: boundary 0xd105d5bf8915b2ceull -> 0x5c37531627d539efull, rows 0x31daa635496f2629ull -> 0xbe9bef110e3c1373ull, final_hash 0xcd9095a392afa563ull -> 0xe9218c7da1f48eabull
//   CloseOrders/0/0: boundary 0xd105d5bf8915b2ceull -> 0x5c37531627d539efull, final_hash 0xcd9095a392afa563ull -> 0xe9218c7da1f48eabull
//   CloseOrders/1/1: boundary 0xfa10291c03058ad9ull -> 0x359923313e616f54ull, rows 0x44a8a845fb940d81ull -> 0xb5c62af9112eea41ull, final_hash 0xaee588c13e83753bull -> 0x5493cdaf6cb43957ull
//   CloseOrders/1/0: boundary 0xfa10291c03058ad9ull -> 0x359923313e616f54ull, final_hash 0xaee588c13e83753bull -> 0x5493cdaf6cb43957ull
//   CloseOrdersSlipped/0/1: boundary 0xc2834ef9bd74b55full -> 0x40c5a78c03effcb4ull, rows 0xf5ebf3cacf1bb613ull -> 0x86f13e8920863005ull, final_hash 0x6c12422a13b3f077ull -> 0xd4b29cd71c1bf95full
//   CloseOrdersSlipped/0/0: boundary 0xc2834ef9bd74b55full -> 0x40c5a78c03effcb4ull, final_hash 0x6c12422a13b3f077ull -> 0xd4b29cd71c1bf95full
//   CloseOrdersSlipped/1/1: boundary 0x71906fcd647a169full -> 0x807012cdd2283145ull, rows 0x5c384d163976870full -> 0xe11e1b898ec834e8ull, final_hash 0x0330185649c756c2ull -> 0x021b24196a0982faull
//   CloseOrdersSlipped/1/0: boundary 0x71906fcd647a169full -> 0x807012cdd2283145ull, final_hash 0x0330185649c756c2ull -> 0x021b24196a0982faull
//   SameBarBatch/0/1: boundary 0x1ee4d2724cccff28ull -> 0x8a164a059578ab8dull, rows 0xf20f7ef590b39dcdull -> 0x195a3c8fb495f3f2ull, final_hash 0x77819f662ca36048ull -> 0x8e9cd7ece0b10463ull
//   SameBarBatch/0/0: boundary 0x1ee4d2724cccff28ull -> 0x8a164a059578ab8dull, final_hash 0x77819f662ca36048ull -> 0x8e9cd7ece0b10463ull
//   SameBarBatch/1/1: boundary 0xbd6e0d279e9729e6ull -> 0x3847edf901bf0336ull, rows 0xeb4f5e6198dd0178ull -> 0x759f8cd1b83c8355ull, final_hash 0x6a0ac704a36bef57ull -> 0xffcc8118cbe22f80ull
//   SameBarBatch/1/0: boundary 0xbd6e0d279e9729e6ull -> 0x3847edf901bf0336ull, final_hash 0x6a0ac704a36bef57ull -> 0xffcc8118cbe22f80ull
//   Random01/0/1: boundary 0xb7cb18e9c32443c1ull -> 0xf735a0cf0ce983f5ull, rows 0xf4ebe6782bc3ee5eull -> 0xc10eacaa7ca851b7ull, final_hash 0x44b3af95af8e40ebull -> 0x267be998bdc0fe3aull
//   Random01/0/0: boundary 0xb7cb18e9c32443c1ull -> 0xf735a0cf0ce983f5ull, final_hash 0x44b3af95af8e40ebull -> 0x267be998bdc0fe3aull
//   Random01/1/1: boundary 0xd8ef670e43a3f4ffull -> 0x4918ffb4dda67e41ull, rows 0x6e941c1e9e09aa71ull -> 0xe31aa22d21c7f1deull, final_hash 0x517f790462c7efb9ull -> 0x451001de8a9a3634ull
//   Random01/1/0: boundary 0xd8ef670e43a3f4ffull -> 0x4918ffb4dda67e41ull, final_hash 0x517f790462c7efb9ull -> 0x451001de8a9a3634ull
//   Random02/0/1: boundary 0xbc3d35821c7f0340ull -> 0x23c5ef1dd3dd7befull, rows 0x6de37f7191594538ull -> 0x9d6061d013de4f2dull, final_hash 0x55cb3a23ce562e01ull -> 0x465671bfd71f1b49ull
//   Random02/0/0: boundary 0xbc3d35821c7f0340ull -> 0x23c5ef1dd3dd7befull, final_hash 0x55cb3a23ce562e01ull -> 0x465671bfd71f1b49ull
//   Random02/1/1: boundary 0xa45a30c7d9cff5b7ull -> 0xeda8dd9b04dd5171ull, rows 0x4fb7e76741a52631ull -> 0x92dae6f76960708cull, final_hash 0x089086fe02b53049ull -> 0xf0d8e6f8c66ba0edull
//   Random02/1/0: boundary 0xa45a30c7d9cff5b7ull -> 0xeda8dd9b04dd5171ull, final_hash 0x089086fe02b53049ull -> 0xf0d8e6f8c66ba0edull
//   Random03/0/1: boundary 0xacc2755c7089fb70ull -> 0x8efdccf7ffce778full, rows 0x9bf3ecdb24c64985ull -> 0x4e448bd28567a84eull, final_hash 0x16b4269636eeaf7aull -> 0xf89c3da9a246c56aull
//   Random03/0/0: boundary 0xacc2755c7089fb70ull -> 0x8efdccf7ffce778full, final_hash 0x16b4269636eeaf7aull -> 0xf89c3da9a246c56aull
//   Random03/1/1: boundary 0x1c932bfdca73b86bull -> 0xa984da78281a6f67ull, rows 0x4cd3711ffc545640ull -> 0x23192b37dc9451faull, final_hash 0x5e606ff70d525f5bull -> 0x58cc7ecc091d34d7ull
//   Random03/1/0: boundary 0x1c932bfdca73b86bull -> 0xa984da78281a6f67ull, final_hash 0x5e606ff70d525f5bull -> 0x58cc7ecc091d34d7ull
//   Random04/0/1: boundary 0x3f2fc4283afc7cc4ull -> 0xd280c250b0a5c7e1ull, rows 0xb7e20a93376bfe8bull -> 0x3f346416821514d1ull, final_hash 0xec2f788ae1bef8fcull -> 0x4baafe4f5ce072deull
//   Random04/0/0: boundary 0x3f2fc4283afc7cc4ull -> 0xd280c250b0a5c7e1ull, final_hash 0xec2f788ae1bef8fcull -> 0x4baafe4f5ce072deull
//   Random04/1/1: boundary 0xadf2b572cb770a1cull -> 0xb7bd621548544961ull, rows 0x4a54644e7d763961ull -> 0x44175452c39d8931ull, final_hash 0xa75420d0ae9c3b6eull -> 0x8a1e40bc7b77aca8ull
//   Random04/1/0: boundary 0xadf2b572cb770a1cull -> 0xb7bd621548544961ull, final_hash 0xa75420d0ae9c3b6eull -> 0x8a1e40bc7b77aca8ull
//   Random05/1/1: boundary 0x13a36719393c2baeull -> 0xa01aa2d37370ef27ull, rows 0xeed6589421e8cda7ull -> 0x575d95342fa85cf5ull, final_hash 0x1c58bcc76863fb17ull -> 0x5fb131e7a5d7a095ull
//   Random05/1/0: boundary 0x13a36719393c2baeull -> 0xa01aa2d37370ef27ull, final_hash 0x1c58bcc76863fb17ull -> 0x5fb131e7a5d7a095ull
//   Random06/0/1: boundary 0x163e7663afe28a2dull -> 0x3f691ea6c5b82a94ull, rows 0x7a488bb30d99363eull -> 0x95903f8eb6032786ull, final_hash 0xa030d47050bdffdaull -> 0x07dd12270224ae8aull
//   Random06/0/0: boundary 0x163e7663afe28a2dull -> 0x3f691ea6c5b82a94ull, final_hash 0xa030d47050bdffdaull -> 0x07dd12270224ae8aull
//   Random06/1/1: boundary 0x0a9324ccde3f4915ull -> 0xed98de32895886baull, rows 0x6239cc3c60c5fd6eull -> 0xc10b04b6ed43f4eaull, final_hash 0x4b67e46b5a3f02a4ull -> 0x9cbe3e2d9e23fb08ull
//   Random06/1/0: boundary 0x0a9324ccde3f4915ull -> 0xed98de32895886baull, final_hash 0x4b67e46b5a3f02a4ull -> 0x9cbe3e2d9e23fb08ull
//   Random07/0/1: boundary 0x974115e531c0338full -> 0x38a6916856b137f8ull, rows 0x9d4ec9276f34e75dull -> 0x3aa6e1f6474d849bull, final_hash 0x1a375024019a0553ull -> 0xa05d024de2de4af1ull
//   Random07/0/0: boundary 0x974115e531c0338full -> 0x38a6916856b137f8ull, final_hash 0x1a375024019a0553ull -> 0xa05d024de2de4af1ull
//   Random07/1/1: boundary 0x9cd7a2146d1dc819ull -> 0x9bff9a3da19955ccull, rows 0x29d399651502d791ull -> 0xf21f6b0c16a83c13ull, final_hash 0xd9742bccbe934936ull -> 0x4c9a943bb069621cull
//   Random07/1/0: boundary 0x9cd7a2146d1dc819ull -> 0x9bff9a3da19955ccull, final_hash 0xd9742bccbe934936ull -> 0x4c9a943bb069621cull
//   Random08/0/1: boundary 0xd37ef6cf9b7af14full -> 0xeea57cda5350bb04ull, rows 0x42be52c508c5526bull -> 0x2f1e61ea38fb2675ull, final_hash 0x8a24a317e5cc18bdull -> 0x88f868b2637805ecull
//   Random08/0/0: boundary 0xd37ef6cf9b7af14full -> 0xeea57cda5350bb04ull, final_hash 0x8a24a317e5cc18bdull -> 0x88f868b2637805ecull
//   Random08/1/1: boundary 0x3c4f2aa9834d7c3dull -> 0xd797b030f1d2f01eull, rows 0xa77ade66b2b9b612ull -> 0x41b80b51926bd33eull, final_hash 0x7d3886c233269af9ull -> 0xd850846761b87002ull
//   Random08/1/0: boundary 0x3c4f2aa9834d7c3dull -> 0xd797b030f1d2f01eull, final_hash 0x7d3886c233269af9ull -> 0xd850846761b87002ull
//   Random09/0/1: boundary 0x92e8370ab3e727c0ull -> 0x0c68e77a3f7b0760ull, rows 0x672a4666a377cd09ull -> 0xff0fbcea65f2d984ull, final_hash 0x306c858f362bd294ull -> 0x8efe821a3ef46d45ull
//   Random09/0/0: boundary 0x92e8370ab3e727c0ull -> 0x0c68e77a3f7b0760ull, final_hash 0x306c858f362bd294ull -> 0x8efe821a3ef46d45ull
//   Random09/1/1: boundary 0xf7f7c43e037a49b5ull -> 0xbdad3983bf4de13eull, rows 0x12ed3c4db0e659e5ull -> 0xf7e0f637f127fad5ull, final_hash 0x355ede665029e361ull -> 0xd5e3868266cf224cull
//   Random09/1/0: boundary 0xf7f7c43e037a49b5ull -> 0xbdad3983bf4de13eull, final_hash 0x355ede665029e361ull -> 0xd5e3868266cf224cull
//   Random10/0/1: boundary 0xaaa0d5096796399dull -> 0xb564a90c13cde858ull, rows 0x8951026f85a19c95ull -> 0x0b6dc08fd115fe0aull, final_hash 0xff504d50c65ba2feull -> 0xb08edbbce30e6189ull
//   Random10/0/0: boundary 0xaaa0d5096796399dull -> 0xb564a90c13cde858ull, final_hash 0xff504d50c65ba2feull -> 0xb08edbbce30e6189ull
//   Random10/1/1: boundary 0xb10de9f0194c4cd0ull -> 0xfe6e546d4d6d57a3ull, rows 0x4f457d291e5d1b50ull -> 0x3e2f50c0d5e7339full, final_hash 0x86f7243983d16b95ull -> 0x71c635959f1365eeull
//   Random10/1/0: boundary 0xb10de9f0194c4cd0ull -> 0xfe6e546d4d6d57a3ull, final_hash 0x86f7243983d16b95ull -> 0x71c635959f1365eeull
//   Random11/0/1: boundary 0xc2d40e2309498204ull -> 0xd329adc42a76a850ull, rows 0x47ab72d92cd1a804ull -> 0xe3aa05fd54484a81ull, final_hash 0xb89b1233521240a5ull -> 0x65c76d0ec8c574fbull
//   Random11/0/0: boundary 0xc2d40e2309498204ull -> 0xd329adc42a76a850ull, final_hash 0xb89b1233521240a5ull -> 0x65c76d0ec8c574fbull
//   Random11/1/1: boundary 0x43ec3bbaca91488aull -> 0x3812719fa8195320ull, rows 0x8b43e1bf1c0c5ffbull -> 0xeac4605f7e20f62aull, final_hash 0x54c5d31ee5a16684ull -> 0x2e6025586772f3c4ull
//   Random11/1/0: boundary 0x43ec3bbaca91488aull -> 0x3812719fa8195320ull, final_hash 0x54c5d31ee5a16684ull -> 0x2e6025586772f3c4ull
//   Random12/0/1: boundary 0xbc3686bf9433a52eull -> 0x07b5b233ea6672bbull, rows 0xaec3d3079e6c1521ull -> 0xd5968b91bb5fbee1ull, final_hash 0x347aaf5cd70466caull -> 0x70c9cc50965fe672ull
//   Random12/0/0: boundary 0xbc3686bf9433a52eull -> 0x07b5b233ea6672bbull, final_hash 0x347aaf5cd70466caull -> 0x70c9cc50965fe672ull
//   Random12/1/1: boundary 0x8647fe7278804323ull -> 0x635610ddcf1e886dull, rows 0x3b87cd70a81d2133ull -> 0xad7f7455ade3d98cull, final_hash 0x42a73d638c1997b3ull -> 0x9eda6cdd6ea9c8c7ull
//   Random12/1/0: boundary 0x8647fe7278804323ull -> 0x635610ddcf1e886dull, final_hash 0x42a73d638c1997b3ull -> 0x9eda6cdd6ea9c8c7ull
//   Random13/0/1: boundary 0x56b98418406a893aull -> 0x925f08aa970fd4d1ull, rows 0xfbcef4d1953ddd45ull -> 0xb5423ffc76e2442aull, final_hash 0x4294104ba715c4e5ull -> 0x6700d4ad6da7f598ull
//   Random13/0/0: boundary 0x56b98418406a893aull -> 0x925f08aa970fd4d1ull, final_hash 0x4294104ba715c4e5ull -> 0x6700d4ad6da7f598ull
//   Random13/1/1: boundary 0x145ca3678c5067c1ull -> 0x208d9b6671c1a676ull, rows 0x4f73ce76a795a693ull -> 0xf16f31eb6a3e9cb5ull, final_hash 0x81d5b4683e107c50ull -> 0x6c24feeadc377b01ull
//   Random13/1/0: boundary 0x145ca3678c5067c1ull -> 0x208d9b6671c1a676ull, final_hash 0x81d5b4683e107c50ull -> 0x6c24feeadc377b01ull
//   Random14/0/1: boundary 0x8102343dedc7f9baull -> 0x317b50a90a8f7e46ull, rows 0x180ca42c3e610d01ull -> 0x34e2cd5d23f7320eull, final_hash 0xf4b4d3629853f062ull -> 0x7e2d50f568de6f0full
//   Random14/0/0: boundary 0x8102343dedc7f9baull -> 0x317b50a90a8f7e46ull, final_hash 0xf4b4d3629853f062ull -> 0x7e2d50f568de6f0full
//   Random14/1/1: boundary 0x295206578d5ff480ull -> 0xfb8e43a765208859ull, rows 0xfd29f8252edce4edull -> 0x5ad0b9e4ad562ef7ull, final_hash 0x441179a0f3e73edfull -> 0x1246d6915dd5918aull
//   Random14/1/0: boundary 0x295206578d5ff480ull -> 0xfb8e43a765208859ull, final_hash 0x441179a0f3e73edfull -> 0x1246d6915dd5918aull
//   Random15/0/1: boundary 0xb3ea7ad42aa97779ull -> 0x5716fadc8c4b0d5bull, rows 0xbe96e9e530c967c1ull -> 0x68620b60c6c34a86ull, final_hash 0x33f7d111d486ddedull -> 0x997aa1f5f5f7b8a6ull
//   Random15/0/0: boundary 0xb3ea7ad42aa97779ull -> 0x5716fadc8c4b0d5bull, final_hash 0x33f7d111d486ddedull -> 0x997aa1f5f5f7b8a6ull
//   Random15/1/1: boundary 0x3835c1c95b71c190ull -> 0xb23d0b67238fd1e7ull, rows 0xc7dddf092d2d415bull -> 0xcedba8eab255eaafull, final_hash 0xebe3ce184f432170ull -> 0x368f2569225769bfull
//   Random15/1/0: boundary 0x3835c1c95b71c190ull -> 0xb23d0b67238fd1e7ull, final_hash 0xebe3ce184f432170ull -> 0x368f2569225769bfull
//   Random16/0/1: boundary 0x9443463c4ce11014ull -> 0x3f9429a53301ca85ull, rows 0xf8517013485b3f4dull -> 0x1888a9b7da1cc3c2ull, final_hash 0xa632bad9177f6447ull -> 0x226dae53316a3b2aull
//   Random16/0/0: boundary 0x9443463c4ce11014ull -> 0x3f9429a53301ca85ull, final_hash 0xa632bad9177f6447ull -> 0x226dae53316a3b2aull
//   Random16/1/1: boundary 0xfbc1982865dc4bf2ull -> 0xbf02f3f6d610391eull, rows 0x69ddeb53e5249c41ull -> 0x497053e8dff2c3e0ull, final_hash 0x3bb26d3efd6a0234ull -> 0x71c34f49d37990fdull
//   Random16/1/0: boundary 0xfbc1982865dc4bf2ull -> 0xbf02f3f6d610391eull, final_hash 0x3bb26d3efd6a0234ull -> 0x71c34f49d37990fdull
//   Random18/0/1: boundary 0x5fc781164fdbdbf7ull -> 0xe23600f528bcdd7bull, rows 0xdffa80df9044f33bull -> 0xebd5ab75ab65addeull, final_hash 0xfe3755cafa818de6ull -> 0xe325154611af7d9full
//   Random18/0/0: boundary 0x5fc781164fdbdbf7ull -> 0xe23600f528bcdd7bull, final_hash 0xfe3755cafa818de6ull -> 0xe325154611af7d9full
//   Random18/1/1: boundary 0x28d9f94548ee4134ull -> 0xa117a73200c4d0d8ull, rows 0xf279e0c2d7ad4a08ull -> 0xf2697328ab5e1a72ull, final_hash 0xc8fcaa37ad2681ecull -> 0x04934ec1a8184ee4ull
//   Random18/1/0: boundary 0x28d9f94548ee4134ull -> 0xa117a73200c4d0d8ull, final_hash 0xc8fcaa37ad2681ecull -> 0x04934ec1a8184ee4ull
//   Random19/0/1: boundary 0x2578d7b317dd9becull -> 0x3dd599a76dbbba23ull, rows 0x59557f1fefa231afull -> 0x74aca03056ff324eull, final_hash 0x7e530ea7e9bb00d6ull -> 0xc5b88ba55d4a4996ull
//   Random19/0/0: boundary 0x2578d7b317dd9becull -> 0x3dd599a76dbbba23ull, final_hash 0x7e530ea7e9bb00d6ull -> 0xc5b88ba55d4a4996ull
//   Random19/1/1: boundary 0x11fcb5008bfc8542ull -> 0x17c3fa52056cbb12ull, rows 0x181811064366b797ull -> 0x662eac99acc2d7d5ull, final_hash 0xb5b2ab25557d9ce4ull -> 0x7a856764b0dc8cb8ull
//   Random19/1/0: boundary 0x11fcb5008bfc8542ull -> 0x17c3fa52056cbb12ull, final_hash 0xb5b2ab25557d9ce4ull -> 0x7a856764b0dc8cb8ull
//   Random20/0/1: boundary 0x4795ce55e278f092ull -> 0x240069001bcbada3ull, rows 0x6739def4111d99a6ull -> 0x213f6b3cc7fb7912ull, final_hash 0x29e3be3fcc918072ull -> 0x330197a267ccc229ull
//   Random20/0/0: boundary 0x4795ce55e278f092ull -> 0x240069001bcbada3ull, final_hash 0x29e3be3fcc918072ull -> 0x330197a267ccc229ull
//   Random20/1/1: boundary 0xa04d5df6a8012a95ull -> 0xc31c3a969214a2c4ull, rows 0xfb09750b63c74c91ull -> 0xd448e6522f1d5b65ull, final_hash 0x84804b1c9915de38ull -> 0x5f606de061bd1774ull
//   Random20/1/0: boundary 0xa04d5df6a8012a95ull -> 0xc31c3a969214a2c4ull, final_hash 0x84804b1c9915de38ull -> 0x5f606de061bd1774ull
//   Random21/0/1: boundary 0x26729ac375542b71ull -> 0x2650b37073d95820ull, rows 0x2ea4f6970b51e0c9ull -> 0x0910aa3a301640a8ull, final_hash 0x274d05295edf06ecull -> 0x473fbafaa3ef43e4ull
//   Random21/0/0: boundary 0x26729ac375542b71ull -> 0x2650b37073d95820ull, final_hash 0x274d05295edf06ecull -> 0x473fbafaa3ef43e4ull
//   Random21/1/1: boundary 0x51dde7af0f801ff0ull -> 0x6f8f15c5a8b2e857ull, rows 0xed6bda6ff2e91c25ull -> 0x0de50cd113ebf7abull, final_hash 0xd0b5041d0d30d22bull -> 0x22055d2921e009d3ull
//   Random21/1/0: boundary 0x51dde7af0f801ff0ull -> 0x6f8f15c5a8b2e857ull, final_hash 0xd0b5041d0d30d22bull -> 0x22055d2921e009d3ull
//   Random22/0/1: boundary 0x3c35d0fc3409545aull -> 0xe23be045f9a8abe6ull, rows 0x289459a9d83dcf63ull -> 0x8679c8d0972904a7ull, final_hash 0xc4d805069c4a36b4ull -> 0x46cc3da0b9089ac1ull
//   Random22/0/0: boundary 0x3c35d0fc3409545aull -> 0xe23be045f9a8abe6ull, final_hash 0xc4d805069c4a36b4ull -> 0x46cc3da0b9089ac1ull
//   Random22/1/1: boundary 0x46d42b9bf96f8dbfull -> 0x25eb6809c245abe1ull, rows 0xc61ebe11092e9bb7ull -> 0xb4c0825d0260f461ull, final_hash 0xaf77291e8769d31full -> 0x2e15840b8b10ee7eull
//   Random22/1/0: boundary 0x46d42b9bf96f8dbfull -> 0x25eb6809c245abe1ull, final_hash 0xaf77291e8769d31full -> 0x2e15840b8b10ee7eull
//   Random24/0/1: boundary 0xae7998ad09f09f7aull -> 0x10955313a67b52caull, rows 0x2e078b985c070260ull -> 0x00617e954b379daeull, final_hash 0x1854a1f9f4a3d97bull -> 0xcf3fa51fbfa4ea2dull
//   Random24/0/0: boundary 0xae7998ad09f09f7aull -> 0x10955313a67b52caull, final_hash 0x1854a1f9f4a3d97bull -> 0xcf3fa51fbfa4ea2dull
//   Random24/1/1: boundary 0x1defabc343733710ull -> 0xe2c892bee5269be4ull, rows 0x5a31e5560954fd71ull -> 0xf232e9ac090d2ed4ull, final_hash 0x29a17a681570c85bull -> 0xda5a2e35ccc1717dull
//   Random24/1/0: boundary 0x1defabc343733710ull -> 0xe2c892bee5269be4ull, final_hash 0x29a17a681570c85bull -> 0xda5a2e35ccc1717dull
//   Random25/0/1: boundary 0x07e6b9cb40382412ull -> 0xccc46bf223ebc080ull, rows 0x67ef493ae25a3a47ull -> 0xcfac6f28c2ed1802ull, final_hash 0x09b8a0954f3e27caull -> 0xf8ee1e7aa8df4c01ull
//   Random25/0/0: boundary 0x07e6b9cb40382412ull -> 0xccc46bf223ebc080ull, final_hash 0x09b8a0954f3e27caull -> 0xf8ee1e7aa8df4c01ull
//   Random25/1/1: boundary 0x23144355d1df6f60ull -> 0xc50df9991d2566fcull, rows 0xb2174560120a3ec8ull -> 0x4b7f805f16c35dfdull, final_hash 0x175ccb5de5ff9ff6ull -> 0x21bcd6104e8bd365ull
//   Random25/1/0: boundary 0x23144355d1df6f60ull -> 0xc50df9991d2566fcull, final_hash 0x175ccb5de5ff9ff6ull -> 0x21bcd6104e8bd365ull
//   Random26/0/1: boundary 0x8add97bc79f4eed8ull -> 0xd811ace52ecfe7f9ull, rows 0x76089d2a60f2b03bull -> 0xa0b443d355db01ecull, final_hash 0xe60d1a08ab2e3e6full -> 0x8ca71da42a210e76ull
//   Random26/0/0: boundary 0x8add97bc79f4eed8ull -> 0xd811ace52ecfe7f9ull, final_hash 0xe60d1a08ab2e3e6full -> 0x8ca71da42a210e76ull
//   Random26/1/1: boundary 0xcc3bc197c790f005ull -> 0x3c8cda44b51df504ull, rows 0x33cb5420c38eaa7dull -> 0x0621b353b516fc75ull, final_hash 0xddd2f53991df857aull -> 0xfc6f4792a0dbc9ddull
//   Random26/1/0: boundary 0xcc3bc197c790f005ull -> 0x3c8cda44b51df504ull, final_hash 0xddd2f53991df857aull -> 0xfc6f4792a0dbc9ddull
//   Random27/0/1: boundary 0x9256b189ba68bea3ull -> 0xd129482ad0f78521ull, rows 0x958d1671c170e18full -> 0xd841a947af8d8c5bull, final_hash 0x70f7b127c522e392ull -> 0x5d34c684aa5301e2ull
//   Random27/0/0: boundary 0x9256b189ba68bea3ull -> 0xd129482ad0f78521ull, final_hash 0x70f7b127c522e392ull -> 0x5d34c684aa5301e2ull
//   Random27/1/1: boundary 0x505583c531027ba4ull -> 0xe654b5dc971ce9e4ull, rows 0xb98058137450a938ull -> 0xbdecb995e70b2952ull, final_hash 0x94de1904cefde26dull -> 0x0ea37f757d7a4501ull
//   Random27/1/0: boundary 0x505583c531027ba4ull -> 0xe654b5dc971ce9e4ull, final_hash 0x94de1904cefde26dull -> 0x0ea37f757d7a4501ull
//   Random28/0/1: boundary 0x51b4ca4263f3d628ull -> 0xc96c1554502037ebull, rows 0xf6099194c8e66357ull -> 0x22e21a642387a4d3ull, trades 0xa35579679c597892ull -> 0xb315918107aeb676ull, final_hash 0xfb480389d470203aull -> 0xfa5b17cc77508cf0ull
//   Random28/0/0: boundary 0x51b4ca4263f3d628ull -> 0xc96c1554502037ebull, trades 0xa35579679c597892ull -> 0xb315918107aeb676ull, final_hash 0xfb480389d470203aull -> 0xfa5b17cc77508cf0ull
//   Random28/1/1: boundary 0xc43bc41443863b0dull -> 0xc11f413da0c9110eull, rows 0xe0dbf72894e9d6adull -> 0xe4fe4a1ed4077ba0ull, final_hash 0x5f83107ff10203a9ull -> 0x3c7b82504f9168b5ull
//   Random28/1/0: boundary 0xc43bc41443863b0dull -> 0xc11f413da0c9110eull, final_hash 0x5f83107ff10203a9ull -> 0x3c7b82504f9168b5ull
//   Random31/0/1: boundary 0x94c6de025e8104bbull -> 0x2f48a67f2d7f7aafull, rows 0x5990d1ebd754a80full -> 0xde560fce49effa1dull, final_hash 0x12810545107c706bull -> 0xcebcd23dca304ebaull
//   Random31/0/0: boundary 0x94c6de025e8104bbull -> 0x2f48a67f2d7f7aafull, final_hash 0x12810545107c706bull -> 0xcebcd23dca304ebaull
//   Random31/1/1: boundary 0x17ef40f8ddd917b7ull -> 0xd96c881a3927f935ull, rows 0xe21f59451f2cf451ull -> 0x5d858d37d39812bcull, final_hash 0x2c1e6a83a85b8cdbull -> 0xa1ff686cd364bf6aull
//   Random31/1/0: boundary 0x17ef40f8ddd917b7ull -> 0xd96c881a3927f935ull, final_hash 0x2c1e6a83a85b8cdbull -> 0xa1ff686cd364bf6aull
//   Random32/0/1: boundary 0x7938e267e99e1ae2ull -> 0x401cac1e4097a091ull, rows 0x830f5d549f720bffull -> 0x4b0794b5b0901ff0ull, final_hash 0x52b7f53f1add68c3ull -> 0x755402423c549e1full
//   Random32/0/0: boundary 0x7938e267e99e1ae2ull -> 0x401cac1e4097a091ull, final_hash 0x52b7f53f1add68c3ull -> 0x755402423c549e1full
//   Random32/1/1: boundary 0x07895e91b01b07e9ull -> 0x4586c43cea4202e0ull, rows 0x3e545e5e55b5b34aull -> 0x0519cfb78b41cc3eull, final_hash 0x650e338da09e0df7ull -> 0x5a042649fd309da3ull
//   Random32/1/0: boundary 0x07895e91b01b07e9ull -> 0x4586c43cea4202e0ull, final_hash 0x650e338da09e0df7ull -> 0x5a042649fd309da3ull
//   Random33/0/1: boundary 0xe3c91c1fe2e77f66ull -> 0x3800188d78bf38d1ull, rows 0x8ed11649e8ee34b0ull -> 0xd9e3121713edfa7cull, final_hash 0x58a3655fa601d4a7ull -> 0xdcdc0acfec99025eull
//   Random33/0/0: boundary 0xe3c91c1fe2e77f66ull -> 0x3800188d78bf38d1ull, final_hash 0x58a3655fa601d4a7ull -> 0xdcdc0acfec99025eull
//   Random33/1/1: boundary 0x3ae199c5f1e09198ull -> 0x02f7237eeebc6e8eull, rows 0xeb34af0b85087c6full -> 0x127cd64c5eb937b5ull, final_hash 0x5537a57c513e7f17ull -> 0x0234ec1608d9420eull
//   Random33/1/0: boundary 0x3ae199c5f1e09198ull -> 0x02f7237eeebc6e8eull, final_hash 0x5537a57c513e7f17ull -> 0x0234ec1608d9420eull
//   Random35/0/1: boundary 0x93532c12dd05c8f8ull -> 0x7f66b48075be86e0ull, rows 0x470485b83257d3cbull -> 0x2b733b1f98259c66ull, final_hash 0x6aeef866f7922647ull -> 0x8aa2580a37361d78ull
//   Random35/0/0: boundary 0x93532c12dd05c8f8ull -> 0x7f66b48075be86e0ull, final_hash 0x6aeef866f7922647ull -> 0x8aa2580a37361d78ull
//   Random35/1/1: boundary 0x1f16fa70bb028179ull -> 0xab532904d5ee771cull, rows 0xebced8f56faf89dcull -> 0x7c24fd8660f9e971ull, final_hash 0xa784e9e042779935ull -> 0xe3b1d10f77652252ull
//   Random35/1/0: boundary 0x1f16fa70bb028179ull -> 0xab532904d5ee771cull, final_hash 0xa784e9e042779935ull -> 0xe3b1d10f77652252ull
//   Random36/0/1: boundary 0x5530362ed60c126dull -> 0xa88ba3e2cf6d5a61ull, rows 0x54bd05607173aa6bull -> 0x5a53d43688153af9ull, final_hash 0x212db54b7b40d9baull -> 0x3eff2b11a8feff91ull
//   Random36/0/0: boundary 0x5530362ed60c126dull -> 0xa88ba3e2cf6d5a61ull, final_hash 0x212db54b7b40d9baull -> 0x3eff2b11a8feff91ull
//   Random36/1/1: boundary 0x10f19e1df0bfc765ull -> 0x0295357029345943ull, rows 0xff9b419c51942aadull -> 0x75045cc6617d2c6full, final_hash 0x0ca6ed8a848b4f88ull -> 0x72a0bcaba87a9a73ull
//   Random36/1/0: boundary 0x10f19e1df0bfc765ull -> 0x0295357029345943ull, final_hash 0x0ca6ed8a848b4f88ull -> 0x72a0bcaba87a9a73ull
//   Random37/0/1: boundary 0x30f7b45c06e02747ull -> 0x430fcc4706e62293ull, rows 0xf8824766258a7c0aull -> 0x1b407691e1df9efeull, final_hash 0x42a2b41cd76e3600ull -> 0x0cfda5999200e705ull
//   Random37/0/0: boundary 0x30f7b45c06e02747ull -> 0x430fcc4706e62293ull, final_hash 0x42a2b41cd76e3600ull -> 0x0cfda5999200e705ull
//   Random37/1/1: boundary 0x2cd9ee6e0acb218bull -> 0x37d4cbfc33b5719eull, rows 0xe626fb41292b2064ull -> 0x97e1b58cefd475f3ull, final_hash 0xf428d94da051f1a3ull -> 0x58ba78481e2c9f5eull
//   Random37/1/0: boundary 0x2cd9ee6e0acb218bull -> 0x37d4cbfc33b5719eull, final_hash 0xf428d94da051f1a3ull -> 0x58ba78481e2c9f5eull
//   Random38/0/1: boundary 0x7a72e075d0bcf84full -> 0xd77b31ee6a5f0d3dull, rows 0x8fb7a63eda294548ull -> 0x6bf2b9d6db115b6aull, final_hash 0x536763f10d3d8e4bull -> 0x15199290c0825656ull
//   Random38/0/0: boundary 0x7a72e075d0bcf84full -> 0xd77b31ee6a5f0d3dull, final_hash 0x536763f10d3d8e4bull -> 0x15199290c0825656ull
//   Random38/1/1: boundary 0xeb586814ea3635e5ull -> 0xd8d4999529bd4698ull, rows 0x7cf6f74496bcc8cfull -> 0xa7a929705335a6eaull, final_hash 0x09474c55e153dae8ull -> 0x44d9b4717c2b74f9ull
//   Random38/1/0: boundary 0xeb586814ea3635e5ull -> 0xd8d4999529bd4698ull, final_hash 0x09474c55e153dae8ull -> 0x44d9b4717c2b74f9ull
//   Random39/0/1: boundary 0xe9c388052a13202aull -> 0x3c7109829604d779ull, rows 0x1dbc13c6b0776cd5ull -> 0x6ca907bbf39fcc2eull, final_hash 0xf4d9f3205c30e58dull -> 0xb9633bc0e7068d48ull
//   Random39/0/0: boundary 0xe9c388052a13202aull -> 0x3c7109829604d779ull, final_hash 0xf4d9f3205c30e58dull -> 0xb9633bc0e7068d48ull
//   Random39/1/1: boundary 0x16fc2000a3efe788ull -> 0x38efcf41a8bf31d7ull, rows 0x5345722bb6f8f5c6ull -> 0x5b21144661b2d54eull, final_hash 0x031d04dd65e46ae9ull -> 0xdd9439083abdc078ull
//   Random39/1/0: boundary 0x16fc2000a3efe788ull -> 0x38efcf41a8bf31d7ull, final_hash 0x031d04dd65e46ae9ull -> 0xdd9439083abdc078ull
//   Random40/0/1: boundary 0x82056ea3cd14b091ull -> 0x92d066f10ca532c8ull, rows 0xac6675ee324c1a9dull -> 0xcaf2d4a713cf53a0ull, final_hash 0xff8928292b458130ull -> 0xc754f4aa4221e904ull
//   Random40/0/0: boundary 0x82056ea3cd14b091ull -> 0x92d066f10ca532c8ull, final_hash 0xff8928292b458130ull -> 0xc754f4aa4221e904ull
//   Random40/1/1: boundary 0xea2aea67bd36b8feull -> 0xedda3193d426477bull, rows 0x583d751d33738ce3ull -> 0x8e666c24d7b5b245ull, final_hash 0xd740260ab955140cull -> 0xa37ad00af21451b1ull
//   Random40/1/0: boundary 0xea2aea67bd36b8feull -> 0xedda3193d426477bull, final_hash 0xd740260ab955140cull -> 0xa37ad00af21451b1ull
//   Random41/0/1: boundary 0x7fae0dae590a2a06ull -> 0x1fda069b99f5c640ull, rows 0xeb3700f17478f99aull -> 0x533c23b35aa4cec8ull, final_hash 0xe1988c325c19350dull -> 0x515f754e33e48e55ull
//   Random41/0/0: boundary 0x7fae0dae590a2a06ull -> 0x1fda069b99f5c640ull, final_hash 0xe1988c325c19350dull -> 0x515f754e33e48e55ull
//   Random41/1/1: boundary 0x7ef708ff93df2105ull -> 0x514020d9dcd73266ull, rows 0xca183a20221f587full -> 0xeb281d4380bbbe21ull, final_hash 0xdebdae0068274179ull -> 0x9f12cd2301b8da41ull
//   Random41/1/0: boundary 0x7ef708ff93df2105ull -> 0x514020d9dcd73266ull, final_hash 0xdebdae0068274179ull -> 0x9f12cd2301b8da41ull
//   Random42/0/1: boundary 0x1c36c6f9257072d0ull -> 0x3cb4ae7fd9b48f07ull, rows 0xccc61f07165cc2bbull -> 0xd0b0aa6cde5345d3ull, final_hash 0x3938f0c23f35c481ull -> 0x89aa51f9506b13c1ull
//   Random42/0/0: boundary 0x1c36c6f9257072d0ull -> 0x3cb4ae7fd9b48f07ull, final_hash 0x3938f0c23f35c481ull -> 0x89aa51f9506b13c1ull
//   Random42/1/1: boundary 0xcc5a06dab05745c3ull -> 0xbec67b6bcab320e8ull, rows 0x279b780c0333235dull -> 0xb82212e2d2983c2dull, final_hash 0xfe8452396cf5c313ull -> 0xfaa46e405b7f1967ull
//   Random42/1/0: boundary 0xcc5a06dab05745c3ull -> 0xbec67b6bcab320e8ull, final_hash 0xfe8452396cf5c313ull -> 0xfaa46e405b7f1967ull
//   Random43/0/1: boundary 0x3230c4ca9a85bc81ull -> 0x0ef1f47045923638ull, rows 0x2c12e4a2a8a73638ull -> 0xbfcd107676ac417aull, final_hash 0x598141c24e351649ull -> 0x7dc885057ff3ae16ull
//   Random43/0/0: boundary 0x3230c4ca9a85bc81ull -> 0x0ef1f47045923638ull, final_hash 0x598141c24e351649ull -> 0x7dc885057ff3ae16ull
//   Random43/1/1: boundary 0xea6a2ed66ea0e0adull -> 0xfa436c851909ef62ull, rows 0xa419d78c390bc110ull -> 0xc52d7c033c01835bull, final_hash 0x64eded952d140076ull -> 0xf0872b36f0c0478dull
//   Random43/1/0: boundary 0xea6a2ed66ea0e0adull -> 0xfa436c851909ef62ull, final_hash 0x64eded952d140076ull -> 0xf0872b36f0c0478dull
//   Random44/0/1: boundary 0x696e38d779f969b3ull -> 0x428e0523687f91bbull, rows 0xecd4b36a793678a2ull -> 0xf093f4cb3b885975ull, final_hash 0xa790713cfd61703aull -> 0x36a58af8445b0a33ull
//   Random44/0/0: boundary 0x696e38d779f969b3ull -> 0x428e0523687f91bbull, final_hash 0xa790713cfd61703aull -> 0x36a58af8445b0a33ull
//   Random44/1/1: boundary 0xe4b01bfef621cc40ull -> 0xfc8f7a8414d17cf7ull, rows 0x12aff34f2be5d18cull -> 0x0f9a6a6588e48ae1ull, final_hash 0xc8470526b19e84d5ull -> 0xb7c273b697699ff6ull
//   Random44/1/0: boundary 0xe4b01bfef621cc40ull -> 0xfc8f7a8414d17cf7ull, final_hash 0xc8470526b19e84d5ull -> 0xb7c273b697699ff6ull
//   Random45/0/1: boundary 0x2bcba0ebccc11c6full -> 0xd320a226c9314fbeull, rows 0x2b431fb4e22ef313ull -> 0x18dea9ebb76ac827ull, final_hash 0x1acb90ed825ee455ull -> 0x39e9c0cee5d02cb2ull
//   Random45/0/0: boundary 0x2bcba0ebccc11c6full -> 0xd320a226c9314fbeull, final_hash 0x1acb90ed825ee455ull -> 0x39e9c0cee5d02cb2ull
//   Random45/1/1: boundary 0xe76d1aa822a400efull -> 0xba78b213363e7453ull, rows 0x13464fddaa283992ull -> 0x32c6f7cdce116f9dull, final_hash 0x793b98d2fd6175daull -> 0x5afa968b5efc152dull
//   Random45/1/0: boundary 0xe76d1aa822a400efull -> 0xba78b213363e7453ull, final_hash 0x793b98d2fd6175daull -> 0x5afa968b5efc152dull
//   Random47/0/1: boundary 0x23bb0900769c951dull -> 0x8b415587165d6e23ull, rows 0x1c9ae7de7a2c8332ull -> 0x872dabc3c6837c49ull, final_hash 0x959c68a6579a5c69ull -> 0x3fae3318d3df3437ull
//   Random47/0/0: boundary 0x23bb0900769c951dull -> 0x8b415587165d6e23ull, final_hash 0x959c68a6579a5c69ull -> 0x3fae3318d3df3437ull
//   Random47/1/1: boundary 0xa981a443d153dba3ull -> 0x7fba22d58cbd5742ull, rows 0xc1d3e14bba2f6ca2ull -> 0x952c13f4b0367030ull, final_hash 0x559e4d89c592a7d1ull -> 0x67a015b13a126f57ull
//   Random47/1/0: boundary 0xa981a443d153dba3ull -> 0x7fba22d58cbd5742ull, final_hash 0x559e4d89c592a7d1ull -> 0x67a015b13a126f57ull
//   Random48/0/1: boundary 0x61058fc7c0ec1a28ull -> 0xa9cdc4fdbf2711f4ull, rows 0xa10d595a24d1c087ull -> 0x626cd0f4b7c32e80ull, final_hash 0x41e9f2a144887b14ull -> 0x6964de82cf42b764ull
//   Random48/0/0: boundary 0x61058fc7c0ec1a28ull -> 0xa9cdc4fdbf2711f4ull, final_hash 0x41e9f2a144887b14ull -> 0x6964de82cf42b764ull
//   Random48/1/1: boundary 0x1495a6b529cfcd63ull -> 0x65ff21f3229cca95ull, rows 0x54746877dcc8bea2ull -> 0x4e9b982f9ab665f5ull, final_hash 0x09e8b8606f92c5b5ull -> 0x65feef2927240d81ull
//   Random48/1/0: boundary 0x1495a6b529cfcd63ull -> 0x65ff21f3229cca95ull, final_hash 0x09e8b8606f92c5b5ull -> 0x65feef2927240d81ull
// Re-harvested once more with -DPINEFORGE_QUIET_BAR_HARVEST after the global exit children change was
// rebased onto main 5089d44d, whose confirmed-bar stream change re-pinned rows of this table: 16 runs
// move from the merged pins, in hash fields only; the same harvest against main reproduces every main row,
// and the trade digests differ from main only in Random28 with the magnifier off (rule 4, above):
//   Random01/0/1: boundary 0xb7cb18e9c32443c1ull -> 0xf735a0cf0ce983f5ull, rows 0xf4ebe6782bc3ee5eull -> 0xc10eacaa7ca851b7ull, final_hash 0x44b3af95af8e40ebull -> 0x267be998bdc0fe3aull
//   Random01/0/0: boundary 0xb7cb18e9c32443c1ull -> 0xf735a0cf0ce983f5ull, final_hash 0x44b3af95af8e40ebull -> 0x267be998bdc0fe3aull
//   Random01/1/1: boundary 0xd8ef670e43a3f4ffull -> 0x4918ffb4dda67e41ull, rows 0x6e941c1e9e09aa71ull -> 0xe31aa22d21c7f1deull, final_hash 0x517f790462c7efb9ull -> 0x451001de8a9a3634ull
//   Random01/1/0: boundary 0xd8ef670e43a3f4ffull -> 0x4918ffb4dda67e41ull, final_hash 0x517f790462c7efb9ull -> 0x451001de8a9a3634ull
//   Random02/0/1: boundary 0xbc3d35821c7f0340ull -> 0x23c5ef1dd3dd7befull, rows 0x6de37f7191594538ull -> 0x9d6061d013de4f2dull, final_hash 0x55cb3a23ce562e01ull -> 0x465671bfd71f1b49ull
//   Random02/0/0: boundary 0xbc3d35821c7f0340ull -> 0x23c5ef1dd3dd7befull, final_hash 0x55cb3a23ce562e01ull -> 0x465671bfd71f1b49ull
//   Random02/1/1: boundary 0xa45a30c7d9cff5b7ull -> 0xeda8dd9b04dd5171ull, rows 0x4fb7e76741a52631ull -> 0x92dae6f76960708cull, final_hash 0x089086fe02b53049ull -> 0xf0d8e6f8c66ba0edull
//   Random02/1/0: boundary 0xa45a30c7d9cff5b7ull -> 0xeda8dd9b04dd5171ull, final_hash 0x089086fe02b53049ull -> 0xf0d8e6f8c66ba0edull
//   Random03/0/1: boundary 0xacc2755c7089fb70ull -> 0x8efdccf7ffce778full, rows 0x9bf3ecdb24c64985ull -> 0x4e448bd28567a84eull, final_hash 0x16b4269636eeaf7aull -> 0xf89c3da9a246c56aull
//   Random03/0/0: boundary 0xacc2755c7089fb70ull -> 0x8efdccf7ffce778full, final_hash 0x16b4269636eeaf7aull -> 0xf89c3da9a246c56aull
//   Random03/1/1: boundary 0x1c932bfdca73b86bull -> 0xa984da78281a6f67ull, rows 0x4cd3711ffc545640ull -> 0x23192b37dc9451faull, final_hash 0x5e606ff70d525f5bull -> 0x58cc7ecc091d34d7ull
//   Random03/1/0: boundary 0x1c932bfdca73b86bull -> 0xa984da78281a6f67ull, final_hash 0x5e606ff70d525f5bull -> 0x58cc7ecc091d34d7ull
//   Random04/0/1: boundary 0x3f2fc4283afc7cc4ull -> 0xd280c250b0a5c7e1ull, rows 0xb7e20a93376bfe8bull -> 0x3f346416821514d1ull, final_hash 0xec2f788ae1bef8fcull -> 0x4baafe4f5ce072deull
//   Random04/0/0: boundary 0x3f2fc4283afc7cc4ull -> 0xd280c250b0a5c7e1ull, final_hash 0xec2f788ae1bef8fcull -> 0x4baafe4f5ce072deull
//   Random04/1/1: boundary 0xadf2b572cb770a1cull -> 0xb7bd621548544961ull, rows 0x4a54644e7d763961ull -> 0x44175452c39d8931ull, final_hash 0xa75420d0ae9c3b6eull -> 0x8a1e40bc7b77aca8ull
//   Random04/1/0: boundary 0xadf2b572cb770a1cull -> 0xb7bd621548544961ull, final_hash 0xa75420d0ae9c3b6eull -> 0x8a1e40bc7b77aca8ull
// expectation corrected (admission and book rules fold, 86 of 276 rows), because the source layer's fold (pineforge-source-adapter/v4) now folds the admission and book rules' new state -- the close-first fact, a refused reversal's mark, the pyramiding records and the exit tombstones, each only while set; every closed trade is unchanged in every Trade field against the engine before this change (the per-trade %.17g dump of every run-pass and the no-hash digests), as are the counts; harvested with this TU's own switch:
//   SameBarBatch/0/1: boundary 0x8a164a059578ab8dull -> 0x4272086ca6ca1522ull; rows 0x195a3c8fb495f3f2ull -> 0x9cce9b3b467cbc06ull
//   SameBarBatch/0/0: boundary 0x8a164a059578ab8dull -> 0x4272086ca6ca1522ull
//   SameBarBatch/1/1: boundary 0x3847edf901bf0336ull -> 0x91becb3314b8352aull; rows 0x759f8cd1b83c8355ull -> 0xc14a15121fc4dafeull
//   SameBarBatch/1/0: boundary 0x3847edf901bf0336ull -> 0x91becb3314b8352aull
//   Random01/0/1: boundary 0xf735a0cf0ce983f5ull -> 0x5df08d6cf796c5d3ull; rows 0xc10eacaa7ca851b7ull -> 0x4dba08a92c4965caull; final 0x267be998bdc0fe3aull -> 0x230bd57fac6b2343ull
//   Random01/0/0: boundary 0xf735a0cf0ce983f5ull -> 0x5df08d6cf796c5d3ull; final 0x267be998bdc0fe3aull -> 0x230bd57fac6b2343ull
//   Random01/1/1: boundary 0x4918ffb4dda67e41ull -> 0x11d5580c3ad2c150ull; rows 0xe31aa22d21c7f1deull -> 0x6dd6f70026c3b02dull; final 0x451001de8a9a3634ull -> 0xcdb5e514bc30f399ull
//   Random01/1/0: boundary 0x4918ffb4dda67e41ull -> 0x11d5580c3ad2c150ull; final 0x451001de8a9a3634ull -> 0xcdb5e514bc30f399ull
//   Random02/0/1: boundary 0x0b6509e69384691aull -> 0x85a9793e7de8f83cull; rows 0x2446e9ce790e8950ull -> 0x102dfa9a83aa052full
//   Random02/0/0: boundary 0x0b6509e69384691aull -> 0x85a9793e7de8f83cull
//   Random02/1/1: boundary 0xd9b975ecbba66cc1ull -> 0x2a001ce40849c83dull; rows 0x04099bcd77418920ull -> 0x65150034e328c19aull
//   Random02/1/0: boundary 0xd9b975ecbba66cc1ull -> 0x2a001ce40849c83dull
//   Random05/1/1: boundary 0xdf482d00a8b5e374ull -> 0xaba4719aa5e8f252ull
//   Random05/1/0: boundary 0xdf482d00a8b5e374ull -> 0xaba4719aa5e8f252ull
//   Random06/0/1: boundary 0x93905ddd8a40a8e9ull -> 0x882130a3d4a37a45ull; rows 0xab6c94fe61d304bcull -> 0x9d48633130e6d805ull
//   Random06/0/0: boundary 0x93905ddd8a40a8e9ull -> 0x882130a3d4a37a45ull
//   Random06/1/1: boundary 0x09d7fe0f1aa61b3full -> 0xaf4ecf82144b1ac8ull; rows 0x676cd5f3f8ed4300ull -> 0xcc93645f8f449125ull
//   Random06/1/0: boundary 0x09d7fe0f1aa61b3full -> 0xaf4ecf82144b1ac8ull
//   Random08/0/1: boundary 0x940251d9fc1847a8ull -> 0xb7867ffc6f92d5b6ull
//   Random08/0/0: boundary 0x940251d9fc1847a8ull -> 0xb7867ffc6f92d5b6ull
//   Random08/1/1: boundary 0x8f792d51d286e4caull -> 0x01b83e2b5cc16f88ull
//   Random08/1/0: boundary 0x8f792d51d286e4caull -> 0x01b83e2b5cc16f88ull
//   Random12/0/1: boundary 0x07b5b233ea6672bbull -> 0xc9b1cbbfa70ad0a3ull; rows 0xd5968b91bb5fbee1ull -> 0x375237f7cb52e5dfull
//   Random12/0/0: boundary 0x07b5b233ea6672bbull -> 0xc9b1cbbfa70ad0a3ull
//   Random12/1/1: boundary 0x635610ddcf1e886dull -> 0xb5036003166df176ull; rows 0xad7f7455ade3d98cull -> 0x15c9d5c766ba819cull
//   Random12/1/0: boundary 0x635610ddcf1e886dull -> 0xb5036003166df176ull
//   Random13/0/1: boundary 0xa86dd8023f9dfc7full -> 0xb66e2e84b38eb678ull; rows 0x39207687f52009f5ull -> 0x5f65b3d7b36ea29full
//   Random13/0/0: boundary 0xa86dd8023f9dfc7full -> 0xb66e2e84b38eb678ull
//   Random13/1/1: boundary 0xdcc52e873a9194c5ull -> 0xb09d4fd7dceabe48ull; rows 0x9c210c2c89c8ff5bull -> 0xd8164625abea467aull
//   Random13/1/0: boundary 0xdcc52e873a9194c5ull -> 0xb09d4fd7dceabe48ull
//   Random14/0/1: boundary 0x317b50a90a8f7e46ull -> 0xd5e2120688f6c7c4ull; rows 0x34e2cd5d23f7320eull -> 0xb74eb65ef72609efull
//   Random14/0/0: boundary 0x317b50a90a8f7e46ull -> 0xd5e2120688f6c7c4ull
//   Random14/1/1: boundary 0xfb8e43a765208859ull -> 0x4dba47723bc1da30ull; rows 0x5ad0b9e4ad562ef7ull -> 0xecf56aeb677c9941ull
//   Random14/1/0: boundary 0xfb8e43a765208859ull -> 0x4dba47723bc1da30ull
//   Random16/0/1: boundary 0x3f9429a53301ca85ull -> 0xb620ea52d6dd3932ull; rows 0x1888a9b7da1cc3c2ull -> 0xf1c68dfa75d41802ull
//   Random16/0/0: boundary 0x3f9429a53301ca85ull -> 0xb620ea52d6dd3932ull
//   Random16/1/1: boundary 0xbf02f3f6d610391eull -> 0x4951556cd1f8d3eaull; rows 0x497053e8dff2c3e0ull -> 0x5067bcffb88ad75dull
//   Random16/1/0: boundary 0xbf02f3f6d610391eull -> 0x4951556cd1f8d3eaull
//   Random26/0/1: boundary 0x059cd95973056346ull -> 0xe59742c6d53a59e9ull; rows 0x84bc9696eadb0bbfull -> 0xf695db5cf061acc2ull
//   Random26/0/0: boundary 0x059cd95973056346ull -> 0xe59742c6d53a59e9ull
//   Random26/1/1: boundary 0x0255fa624dfed493ull -> 0xd3eba03324d377beull; rows 0x4aa6b978b4bb9995ull -> 0xd428da4ca60dbc80ull
//   Random26/1/0: boundary 0x0255fa624dfed493ull -> 0xd3eba03324d377beull
//   Random27/0/1: boundary 0x7eb9ce984b56586cull -> 0x922525ed0e0ac261ull; rows 0x1769e70c36959215ull -> 0xbb91aa8b02f75e5dull; final 0x11c88e4bb89b615full -> 0x44b2b289f46ef934ull
//   Random27/0/0: boundary 0x7eb9ce984b56586cull -> 0x922525ed0e0ac261ull; final 0x11c88e4bb89b615full -> 0x44b2b289f46ef934ull
//   Random27/1/1: boundary 0x4bc4e65f6de46606ull -> 0x05e1e2c7849e1a23ull; rows 0x0e9065156ad84593ull -> 0x609c20acd1c81b42ull; final 0xa74668b564b145f4ull -> 0x47be5c4fe4e9f14bull
//   Random27/1/0: boundary 0x4bc4e65f6de46606ull -> 0x05e1e2c7849e1a23ull; final 0xa74668b564b145f4ull -> 0x47be5c4fe4e9f14bull
//   Random28/0/1: boundary 0xc96c1554502037ebull -> 0xbb9929fd869d83ecull; rows 0x22e21a642387a4d3ull -> 0xaf3b8ed5ced5375bull
//   Random28/0/0: boundary 0xc96c1554502037ebull -> 0xbb9929fd869d83ecull
//   Random28/1/1: boundary 0xc11f413da0c9110eull -> 0xf8578fbbeaa81481ull; rows 0xe4fe4a1ed4077ba0ull -> 0x3e0acad585be86d9ull
//   Random28/1/0: boundary 0xc11f413da0c9110eull -> 0xf8578fbbeaa81481ull
//   Random32/0/1: boundary 0x401cac1e4097a091ull -> 0xb60b6c948bed15c6ull; rows 0x4b0794b5b0901ff0ull -> 0xb9418d6c8a8019adull
//   Random32/0/0: boundary 0x401cac1e4097a091ull -> 0xb60b6c948bed15c6ull
//   Random32/1/1: boundary 0x4586c43cea4202e0ull -> 0x2bfd687e5d081a07ull; rows 0x0519cfb78b41cc3eull -> 0xb78e2496d66141b5ull
//   Random32/1/0: boundary 0x4586c43cea4202e0ull -> 0x2bfd687e5d081a07ull
//   Random33/0/1: boundary 0xa5d5f0be4a174ee0ull -> 0x721216edad992e1dull; rows 0x946aee715f170460ull -> 0x467303755631d3f7ull
//   Random33/0/0: boundary 0xa5d5f0be4a174ee0ull -> 0x721216edad992e1dull
//   Random33/1/1: boundary 0x6d63842ccde05cf6ull -> 0xc58b299eef4ec679ull; rows 0x538032f14405b847ull -> 0x098db146c52cdba4ull
//   Random33/1/0: boundary 0x6d63842ccde05cf6ull -> 0xc58b299eef4ec679ull
//   Random35/0/1: boundary 0x9cb5b0a5def223b9ull -> 0xcb20cc7879d5dd93ull; rows 0x33f31b56f2e5e7eeull -> 0x9035c0800d822d83ull
//   Random35/0/0: boundary 0x9cb5b0a5def223b9ull -> 0xcb20cc7879d5dd93ull
//   Random35/1/1: boundary 0x3da4a7074c44ca84ull -> 0x6c694165432ec0aeull; rows 0x7c4219c074c408a9ull -> 0xb52f088513e02e11ull
//   Random35/1/0: boundary 0x3da4a7074c44ca84ull -> 0x6c694165432ec0aeull
//   Random36/0/1: boundary 0x31a11ede5003bbbbull -> 0x4c539c1e1279ea93ull
//   Random36/0/0: boundary 0x31a11ede5003bbbbull -> 0x4c539c1e1279ea93ull
//   Random36/1/1: boundary 0xa1d744b27afae188ull -> 0x3f4f63cc5f1e5e4full
//   Random36/1/0: boundary 0xa1d744b27afae188ull -> 0x3f4f63cc5f1e5e4full
//   Random37/0/1: boundary 0x430fcc4706e62293ull -> 0xc6cb57f1ce8eefbbull; rows 0x1b407691e1df9efeull -> 0x4860a22a5843d96aull
//   Random37/0/0: boundary 0x430fcc4706e62293ull -> 0xc6cb57f1ce8eefbbull
//   Random37/1/1: boundary 0x37d4cbfc33b5719eull -> 0x01d411837a3a9d62ull; rows 0x97e1b58cefd475f3ull -> 0x7a591ccd47474fc2ull
//   Random37/1/0: boundary 0x37d4cbfc33b5719eull -> 0x01d411837a3a9d62ull
//   Random38/0/1: boundary 0x6d9025b5cc19eae3ull -> 0x2f6d38ecf3660bbdull; rows 0x8c8ed908f07f4a43ull -> 0xdde4a1d753baf311ull
//   Random38/0/0: boundary 0x6d9025b5cc19eae3ull -> 0x2f6d38ecf3660bbdull
//   Random38/1/1: boundary 0x901689f14879fa92ull -> 0x704e2efa24abca57ull; rows 0xfd9d2b3590ae297bull -> 0x83619f47c2632492ull
//   Random38/1/0: boundary 0x901689f14879fa92ull -> 0x704e2efa24abca57ull
//   Random40/0/1: boundary 0x92d066f10ca532c8ull -> 0xdc43658be7d34abfull
//   Random40/0/0: boundary 0x92d066f10ca532c8ull -> 0xdc43658be7d34abfull
//   Random40/1/1: boundary 0xedda3193d426477bull -> 0xc8903bbbff4a0a85ull
//   Random40/1/0: boundary 0xedda3193d426477bull -> 0xc8903bbbff4a0a85ull
//   Random41/0/1: boundary 0x1fda069b99f5c640ull -> 0x6060dfbdc91677f4ull; rows 0x533c23b35aa4cec8ull -> 0x6be88d98095a127aull
//   Random41/0/0: boundary 0x1fda069b99f5c640ull -> 0x6060dfbdc91677f4ull
//   Random41/1/1: boundary 0x514020d9dcd73266ull -> 0x9655672bb08846d8ull; rows 0xeb281d4380bbbe21ull -> 0x65f1a64a95568f3bull
//   Random41/1/0: boundary 0x514020d9dcd73266ull -> 0x9655672bb08846d8ull
//   Random45/0/1: boundary 0xbcf622485b8343dfull -> 0xbf7d21e38106b05dull; rows 0xba395bcb3696a8a7ull -> 0xe5487eb42c395b04ull
//   Random45/0/0: boundary 0xbcf622485b8343dfull -> 0xbf7d21e38106b05dull
//   Random45/1/1: boundary 0xbe5fe3159d86e0cfull -> 0x2909929a3dbedb12ull; rows 0x7fdcbc656d6928b0ull -> 0xaad64569b7a940b5ull
//   Random45/1/0: boundary 0xbe5fe3159d86e0cfull -> 0x2909929a3dbedb12ull
// expectation corrected (resting-limit tick reach, 14 of 276 rows), because a calc_on_order_fills limit exit that closes the position held when it is placed, on the chart path and not yet reached where it is placed, rests at its tick-built threshold (RestingLimitTickReach, src/compat/pine/callback_lifecycle_rules.hpp): the request's trigger price moves in the source folds, the recorded rows and the final hash. Every closed trade keeps its fill (side, quantity, entry and exit time and price) and every money field; only CalcOnFills' trade digest moves, on entry_incarnation alone: on bar 4 its long's 102.75 exit limit is matched where its threshold is crossed on the way up, before the buy stop the bar's high fills, instead of at the high beside that stop, and booked at 102.75 either way; at that shared point main submits the stop entry the fill's recalculation delays one callback earlier, under an incarnation the next re-issue replaces, so here every later incarnation is one lower. Every count is unchanged; harvested with this TU's harvest switch against main 44eab7b1 (every old row reproduced) and this tree:
//   CalcOnFills/0/1: boundary 0xd72b0332fd230d12ull -> 0xb0b39b5f6f0a6911ull; rows 0xccaa3a371697d096ull -> 0xc084142a8d1a22caull; trades 0x6f29557db540e116ull -> 0xddcf84c49adba0d9ull; final 0x782b53f3b9208eadull -> 0x1ef9b2973605fbf9ull
//   CalcOnFills/0/0: boundary 0xd72b0332fd230d12ull -> 0xb0b39b5f6f0a6911ull; trades 0x6f29557db540e116ull -> 0xddcf84c49adba0d9ull; final 0x782b53f3b9208eadull -> 0x1ef9b2973605fbf9ull
//   Random08/0/1: boundary 0xb7867ffc6f92d5b6ull -> 0xeda2306e3464ed04ull
//   Random08/0/0: boundary 0xb7867ffc6f92d5b6ull -> 0xeda2306e3464ed04ull
//   Random10/0/1: boundary 0x43507c7025af0a6full -> 0xa9bd9cb86a3f80e4ull; rows 0xe11899f309400695ull -> 0x5c107f2327471892ull
//   Random10/0/0: boundary 0x43507c7025af0a6full -> 0xa9bd9cb86a3f80e4ull
//   Random20/0/1: boundary 0x7129359fdae8391bull -> 0xb3082baa28ce121eull
//   Random20/0/0: boundary 0x7129359fdae8391bull -> 0xb3082baa28ce121eull
//   Random22/0/1: boundary 0x5dfb44cfc3fa35a6ull -> 0xdee5a34184585dabull; rows 0x2198153265e4d6d8ull -> 0x433eed1e41804028ull
//   Random22/0/0: boundary 0x5dfb44cfc3fa35a6ull -> 0xdee5a34184585dabull
//   Random40/0/1: boundary 0xdc43658be7d34abfull -> 0xe779b6dee0e07501ull; rows 0xcaf2d4a713cf53a0ull -> 0x2e9b4f64942449ffull
//   Random40/0/0: boundary 0xdc43658be7d34abfull -> 0xe779b6dee0e07501ull
//   Random45/0/1: boundary 0xbf7d21e38106b05dull -> 0x5e7de0663f133e9eull
//   Random45/0/0: boundary 0xbf7d21e38106b05dull -> 0x5e7de0663f133e9eull
// expectation corrected (cross-side exit binding, 12 of 276 rows; approved re-pin of 2026-10-05), because a global strategy.exit called while a position is held now binds to that position: an entry order of the other side working beside it no longer lends the exit its side or price basis (ExitBindingRuleSwitches::global_exit_binds_held_position, tests/fixtures/cross_side_exit). Fills move in three random runs. Random27 trade 18 (17 under the magnifier), Random31 trade 5 and Random12 trade 2 fill at the exit's own stop or limit, which the bar touches exactly on the held side, while the resting opposite entry is not reached on that bar (the pinned mechanism); Random31 trade 6 follows from trade 5 (the opposite limit fills from flat at its placement size, which TradingView does on the exit's own bar; on this later bar that is an inference). Random12 trades 4-6 (magnifier off) are a known divergence, recorded by decision: the rule's skip at that call (bar 14) is caused by the short limit A at 96.25, the short stop S at the exit's own stop is placed after the exit, and no tape has this exit-first call order (tests/fixtures/cross_side_exit/README.md, "Known divergences"). Harvested with this TU's own switch:
//   Random12/0/1: boundary 0xc9b1cbbfa70ad0a3ull -> 0xc2535a393a8937a1ull; rows 0x375237f7cb52e5dfull -> 0x71519a2abd2ee28full; trades 0xe801e0d8eaffcc6bull -> 0x6715f7cc0284d4bfull; final 0x70c9cc50965fe672ull -> 0x3f10e8f5e124af9bull; boundary_count 92 -> 93
//   Random12/0/0: boundary 0xc9b1cbbfa70ad0a3ull -> 0xc2535a393a8937a1ull; trades 0xe801e0d8eaffcc6bull -> 0x6715f7cc0284d4bfull; final 0x70c9cc50965fe672ull -> 0x3f10e8f5e124af9bull; boundary_count 92 -> 93
//   Random12/1/1: boundary 0xb5036003166df176ull -> 0x5e8b8ec8c5021d3cull; rows 0x15c9d5c766ba819cull -> 0x4ee908debc94002bull; trades 0x16fca020c807a384ull -> 0x0ee91af28863839dull; final 0x9eda6cdd6ea9c8c7ull -> 0x019b4ab5e79cc70cull
//   Random12/1/0: boundary 0xb5036003166df176ull -> 0x5e8b8ec8c5021d3cull; trades 0x16fca020c807a384ull -> 0x0ee91af28863839dull; final 0x9eda6cdd6ea9c8c7ull -> 0x019b4ab5e79cc70cull
//   Random27/0/1: boundary 0x922525ed0e0ac261ull -> 0xcc4ed07d3d8c6b8full; rows 0xbb91aa8b02f75e5dull -> 0xff04f7b878b566ffull; trades 0xbfe2f70bda5f466dull -> 0x52ab6af8447acd3bull; final 0x44b2b289f46ef934ull -> 0x5692870f1c62d435ull
//   Random27/0/0: boundary 0x922525ed0e0ac261ull -> 0xcc4ed07d3d8c6b8full; trades 0xbfe2f70bda5f466dull -> 0x52ab6af8447acd3bull; final 0x44b2b289f46ef934ull -> 0x5692870f1c62d435ull
//   Random27/1/1: boundary 0x05e1e2c7849e1a23ull -> 0x7bf306d7fc9978c6ull; rows 0x609c20acd1c81b42ull -> 0x61a010c40cb1b244ull; trades 0x0bb88d26b3dc8cc1ull -> 0x4207e62ad16dcaceull; final 0x47be5c4fe4e9f14bull -> 0x88ff49f11243b63cull
//   Random27/1/0: boundary 0x05e1e2c7849e1a23ull -> 0x7bf306d7fc9978c6ull; trades 0x0bb88d26b3dc8cc1ull -> 0x4207e62ad16dcaceull; final 0x47be5c4fe4e9f14bull -> 0x88ff49f11243b63cull
//   Random31/0/1: boundary 0x1003f1ca9d62740full -> 0xa66add0a9d8d457aull; rows 0x5c48e4c1bfa57985ull -> 0x47b181c4149b3c24ull; trades 0x101e40b9d91b7277ull -> 0xd7de13694b99692cull; final 0xc1eb7c94186e233bull -> 0x4bf8237d26e3471aull
//   Random31/0/0: boundary 0x1003f1ca9d62740full -> 0xa66add0a9d8d457aull; trades 0x101e40b9d91b7277ull -> 0xd7de13694b99692cull; final 0xc1eb7c94186e233bull -> 0x4bf8237d26e3471aull
//   Random31/1/1: boundary 0xe52214dfd2bcc0ccull -> 0x865ffa038adef631ull; rows 0xbe7a3e7d201789eeull -> 0x6170e48ffd9971a8ull; trades 0x2a8f80e16d64b4eeull -> 0x3e69808e7cbdfee8ull; final 0xa1ff686cd364bf6aull -> 0x82c196a406716d37ull
//   Random31/1/0: boundary 0xe52214dfd2bcc0ccull -> 0x865ffa038adef631ull; trades 0x2a8f80e16d64b4eeull -> 0x3e69808e7cbdfee8ull; final 0xa1ff686cd364bf6aull -> 0x82c196a406716d37ull
// expectation corrected (void global exit, 21 of 276 rows), because a strategy.exit without from_entry called while no position is held and no entry order of any id is working is now void, as TradingView voids it (MarginOpeningSwitches::void_flat_global_exit, tests/fixtures/margin_open_rules exit-before-entry/): the placement rows of its legs carry void_global_issue, which the source fold folds where it is set, and a market entry's opening fill withdraws the legs still working (a stop or limit entry's fill clears the flag). No closed trade moves in any run-pass of the suite: every Trade field is equal (per-run-pass dumps, doubles as %.17g, rule on against off and against main 7a1f01c0). The source folds, the recorded rows and the final hash move; the trade digest and the three counts do not. In Random38 (process_orders_on_close) the void call's legs no longer reserve the position, so the exit of another id called on the next bar, with the position held, is placed (two requests): the entry opened later and still open at the range end carries entry_incarnation 36 instead of 34 on its range-end row, which no pinned value folds, with every fill and money field equal. Harvested with this TU's harvest switch against main 7a1f01c0 (every old row reproduced) and this tree:
//   Random03/0/1: boundary 0x55f5fbb1ad46af78ull -> 0xbdb93fa28eafaf67ull; rows 0x91c200dd67f2c6d3ull -> 0x3f954e7db9ca305bull
//   Random03/0/0: boundary 0x55f5fbb1ad46af78ull -> 0xbdb93fa28eafaf67ull
//   Random03/1/1: boundary 0xb587dcd78562fc33ull -> 0x6b64122da4ca568eull; rows 0xefbf3dbd57d0d024ull -> 0xd80070edadcc4443ull
//   Random03/1/0: boundary 0xb587dcd78562fc33ull -> 0x6b64122da4ca568eull
//   Random11/1/1: rows 0x7edce871e6834062ull -> 0xd9c32d1755e6c271ull
//   Random14/0/1: rows 0xb74eb65ef72609efull -> 0x4cf1408ac85b3af3ull; final 0x7e2d50f568de6f0full -> 0xe9942fab81107789ull
//   Random14/0/0: final 0x7e2d50f568de6f0full -> 0xe9942fab81107789ull
//   Random14/1/1: rows 0xecf56aeb677c9941ull -> 0x02d842727eecbc5aull; final 0x1246d6915dd5918aull -> 0x178ae54b70cc58d8ull
//   Random14/1/0: final 0x1246d6915dd5918aull -> 0x178ae54b70cc58d8ull
//   Random19/0/1: boundary 0x3dd599a76dbbba23ull -> 0x67ba0c315d3f9ebaull; rows 0x74aca03056ff324eull -> 0xae6d6cdfe6e1fcfcull
//   Random19/0/0: boundary 0x3dd599a76dbbba23ull -> 0x67ba0c315d3f9ebaull
//   Random21/0/1: rows 0x81e0f928e01ffa95ull -> 0xa614136f30ebb4c4ull
//   Random21/1/1: rows 0xd17c057281827be5ull -> 0x8a8200181e377af9ull
//   Random32/0/1: boundary 0xb60b6c948bed15c6ull -> 0x2b7f705fed925324ull; rows 0xb9418d6c8a8019adull -> 0x340717730fae4af1ull
//   Random32/0/0: boundary 0xb60b6c948bed15c6ull -> 0x2b7f705fed925324ull
//   Random32/1/1: boundary 0x2bfd687e5d081a07ull -> 0x68eec2a1a8c5d377ull; rows 0xb78e2496d66141b5ull -> 0x551bf0c8c86ecb7eull
//   Random32/1/0: boundary 0x2bfd687e5d081a07ull -> 0x68eec2a1a8c5d377ull
//   Random38/0/1: boundary 0x2f6d38ecf3660bbdull -> 0x44582b645746f7e3ull; rows 0xdde4a1d753baf311ull -> 0x2970e461ad22bfe2ull; final 0x19d253ed4d87496cull -> 0x1f3b574f933a28d6ull
//   Random38/0/0: boundary 0x2f6d38ecf3660bbdull -> 0x44582b645746f7e3ull; final 0x19d253ed4d87496cull -> 0x1f3b574f933a28d6ull
//   Random38/1/1: boundary 0x704e2efa24abca57ull -> 0xb1592d34fa1aabe6ull; rows 0x83619f47c2632492ull -> 0xf09509a8d87409d5ull; final 0x2e7ba5256d8f738full -> 0xbdbb7af40b2ce916ull
//   Random38/1/0: boundary 0x704e2efa24abca57ull -> 0xb1592d34fa1aabe6ull; final 0x2e7ba5256d8f738full -> 0xbdbb7af40b2ce916ull

// Quiet-bar pins re-harvested on 2e976fb11f.
// Provenance: values measured by the test's harvest mode on a lab build.
// Harvest: this test's generator output.
// 152 of 276 rows moved. The generator owns the rows; never edit a row by hand.
// Integration head (7ca2baba67), harvested with engine 8825bf1cd2 (the integration head with
// the harvest switch on): 690 values moved over 276 rows (boundary 276, rows digest 138 of the 138 recording-on runs,
// final hash 276); trades digest and the three counts moved 0. Cause: the exit and trade scratch folds of 3c6f46d159
// (pine_state_hash.cpp hash_exit_scratch, hash_host_extension) and the provider's context.versions of 4b5ef3dd28
// (pine_adapter.cpp, the versions != nullptr byte); design, not a bug. The generator owns the rows.
// Quiet-bar correction, cloud harvest (tree = integration head cbe572be40 + commit 82ab96884e):
// 276 of 276 rows moved by removal of the 8-byte f.u(scratch->next_scope) fold (boundary 276, rows digest 138
// of the 138 recording-on runs, final hash 276); trades digest and the three counts moved 0. Cause: the hash correction
// commit 82ab96884e removes a scope-allocation counter, not state; retained records, store digest and run identity
// stay folded; design, not a bug. The generator owns the rows; never edit a row by hand.
// expectation corrected (4 of 276 rows), because PineExecutionAdapter::close("") and close_all() now store the
// pending entry's real source id as its replacement key (they stored the empty string of a moved-from SourceId), and
// pine_state_hash.cpp:421 folds every pending_entries_ key into the broker-state hash; harvested by the generator
// (both harvest switches on, tree = the 1.7.0 picks head 57e662382d, lab build). Only
// the recorded-row digest of the four recording-on runs moves; boundary, trades, final hash and the three counts move 0:
//   Random04/0/1: rows 0xf480f8181bae5e22ull -> 0x12f4bc1dbf5462a9ull
//   Random04/1/1: rows 0x0bfef7bf4399c9efull -> 0x44d6c1b4d3679459ull
//   Random47/0/1: rows 0xa5a52271fecdd848ull -> 0xaea6d134627770e5ull
//   Random47/1/1: rows 0x444d0421e13052bcull -> 0x257dccd41929d526ull
// Pins the behaviour of the reversal-bookkeeping fix (credited-cohort skip in
// the purge, no closed-trade debit on a flip), harvested on a CLOUD build.
// A reversal on an id with opposite-side history preserves its newly credited
// opening: the purge skips the credited cohort, and the closed-trade debit
// is skipped on a position flip. Entries are no longer admitted past the
// pyramiding cap; closed-row counts differ. The same-glue OLD harvest
// reproduced the committed pins.
// Re-harvested with PINEFORGE_QUIET_BAR_HARVEST: 132 of 276 rows change,
// all flagged reversal_on_reused_id; every other row is retained byte for byte.
// expectation corrected (44 of 276 rows, in 13 Random scenarios) after the commits since the last harvest (3216b32c
// changes trades; 1d50de6e changes events); which commit moves which row was NOT COMPARED. The red-first
// test_reversal_purge_working_only fails before 1d50de6e and passes with it. Harvested by the generator
// (-DPINEFORGE_QUIET_BAR_HARVEST) on a cloud build of 077d8158. Moved: boundary 44, rows digest 22 (the
// recording-on runs), trades digest 28, final hash 42, boundary_count 2, trade_count 10, row_count 0 (the other
// 232 rows are byte-identical):
//   Random08/1/1: boundary 0x9d37d1cb690d0c02ull -> 0x0d21200e5dd7d359ull; rows 0x43e5f1e789266c92ull -> 0xa1ff09be042f9bcaull; trades 0xe0c0cf797b6f9949ull -> 0x7ef7b43446e79c94ull; final 0xdc3128069d7af835ull -> 0xaa9e12af8a99b30aull
//   Random08/1/0: boundary 0x9d37d1cb690d0c02ull -> 0x0d21200e5dd7d359ull; trades 0xe0c0cf797b6f9949ull -> 0x7ef7b43446e79c94ull; final 0xdc3128069d7af835ull -> 0xaa9e12af8a99b30aull
//   Random10/0/1: boundary 0xa0ad680a43b03adbull -> 0x41e17541bd5394c0ull; rows 0x6ff81f3bd7f64dd2ull -> 0x7951d71a127c9007ull
//   Random10/0/0: boundary 0xa0ad680a43b03adbull -> 0x41e17541bd5394c0ull
//   Random10/1/1: boundary 0x0ff4023f11253d63ull -> 0x0a03e5b7d8c1cf08ull; rows 0x465269317b35cd9bull -> 0xd4e373ff2bb47869ull; trades 0x36fb31bb06edb88cull -> 0xa667e09df682704cull; final 0xa55390a4373f61f3ull -> 0x4aea474d3e0c2336ull
//   Random10/1/0: boundary 0x0ff4023f11253d63ull -> 0x0a03e5b7d8c1cf08ull; trades 0x36fb31bb06edb88cull -> 0xa667e09df682704cull; final 0xa55390a4373f61f3ull -> 0x4aea474d3e0c2336ull
//   Random15/0/1: boundary 0xc76f4b2bf8753fe5ull -> 0x31277135f37314d7ull; rows 0xe7e090ee8ad72c88ull -> 0xd15171d28e7b56eeull; final 0xed0d46d133a137cbull -> 0x6b18be4c9af9357aull
//   Random15/0/0: boundary 0xc76f4b2bf8753fe5ull -> 0x31277135f37314d7ull; final 0xed0d46d133a137cbull -> 0x6b18be4c9af9357aull
//   Random18/0/1: boundary 0x53e797f5a68e5befull -> 0x0d5816f053d73aeaull; rows 0xf64493f8efe729b2ull -> 0x470ab0058e200a48ull; trades 0xd8b1ce3cab1f5711ull -> 0x0e5cec57add7d973ull; final 0xce921b506ee32752ull -> 0xf5ac675303c8a09full; boundary_count 75 -> 73; trade_count 9 -> 8
//   Random18/0/0: boundary 0x53e797f5a68e5befull -> 0x0d5816f053d73aeaull; trades 0xd8b1ce3cab1f5711ull -> 0x0e5cec57add7d973ull; final 0xce921b506ee32752ull -> 0xf5ac675303c8a09full; boundary_count 75 -> 73; trade_count 9 -> 8
//   Random19/0/1: boundary 0x3e0cc5e0c08ddaedull -> 0xdaee39f9d616305dull; rows 0x1da14c2d252dab93ull -> 0xe35691798530f24dull; final 0x2fb4637b0be4c0ddull -> 0x0f560be8eeac5ef1ull
//   Random19/0/0: boundary 0x3e0cc5e0c08ddaedull -> 0xdaee39f9d616305dull; final 0x2fb4637b0be4c0ddull -> 0x0f560be8eeac5ef1ull
//   Random19/1/1: boundary 0x96051ddd52c2a248ull -> 0xcacf8edd56474d22ull; rows 0x75cb85c9c4f4b5d1ull -> 0x5e27c02d7ad7f195ull; final 0xafc7e4ba2802de98ull -> 0xb24094df1d56e2ddull
//   Random19/1/0: boundary 0x96051ddd52c2a248ull -> 0xcacf8edd56474d22ull; final 0xafc7e4ba2802de98ull -> 0xb24094df1d56e2ddull
//   Random20/0/1: boundary 0x307e62b5ddf83786ull -> 0x62c40d4d454dc4d3ull; rows 0xa121f72ed2e7f338ull -> 0xb4628ea564845927ull; final 0x567c98862592c354ull -> 0xc76c4791ecddc6f2ull
//   Random20/0/0: boundary 0x307e62b5ddf83786ull -> 0x62c40d4d454dc4d3ull; final 0x567c98862592c354ull -> 0xc76c4791ecddc6f2ull
//   Random20/1/1: boundary 0xd55066722e224a20ull -> 0x7b6a1fc1cdfd15ddull; rows 0x17a99145d32042abull -> 0xffd184c6ff953a3full; final 0x634a8674e2c63596ull -> 0x36df3f139216fc4eull
//   Random20/1/0: boundary 0xd55066722e224a20ull -> 0x7b6a1fc1cdfd15ddull; final 0x634a8674e2c63596ull -> 0x36df3f139216fc4eull
//   Random21/0/1: boundary 0x301e7046f249a35full -> 0xe9c77424dace6684ull; rows 0x847a4467e1fbe947ull -> 0x6e46a7afe2d275c2ull; trades 0x90f606000370fe62ull -> 0x5770c22e57132353ull; final 0x1e7fc81ff0450a18ull -> 0xc83740363a304e77ull
//   Random21/0/0: boundary 0x301e7046f249a35full -> 0xe9c77424dace6684ull; trades 0x90f606000370fe62ull -> 0x5770c22e57132353ull; final 0x1e7fc81ff0450a18ull -> 0xc83740363a304e77ull
//   Random21/1/1: boundary 0x1e15ff0d9ca1abbcull -> 0x8feaf3680408c553ull; rows 0x23c56d3a9f88d08aull -> 0xe40ee9b0d31304b6ull; trades 0x67d60b5689dff049ull -> 0x18bb6111e044d6b7ull; final 0x289f57abfc80d534ull -> 0x6df7f28f32e2abb5ull
//   Random21/1/0: boundary 0x1e15ff0d9ca1abbcull -> 0x8feaf3680408c553ull; trades 0x67d60b5689dff049ull -> 0x18bb6111e044d6b7ull; final 0x289f57abfc80d534ull -> 0x6df7f28f32e2abb5ull
//   Random28/1/1: boundary 0x0a8d9a3bb41486f3ull -> 0x9f309b75fcce78c8ull; rows 0xe3a5ce68b0efa238ull -> 0xdf075de8fdc7865bull; trades 0xe8632e16032f1923ull -> 0x6b70540c8d0548b9ull; final 0xa8c30654d4a3ef3cull -> 0x68cd3c35bf410322ull
//   Random28/1/0: boundary 0x0a8d9a3bb41486f3ull -> 0x9f309b75fcce78c8ull; trades 0xe8632e16032f1923ull -> 0x6b70540c8d0548b9ull; final 0xa8c30654d4a3ef3cull -> 0x68cd3c35bf410322ull
//   Random33/0/1: boundary 0x027be0420225af4full -> 0x466cb1bcc7faae40ull; rows 0x8fc3340a8b519225ull -> 0x1e464c611d63bb00ull; trades 0x011e89871f23d05bull -> 0xa9ba7eec074f6f6eull; final 0x42d99eb899cb72adull -> 0x3a79925341dbd43eull
//   Random33/0/0: boundary 0x027be0420225af4full -> 0x466cb1bcc7faae40ull; trades 0x011e89871f23d05bull -> 0xa9ba7eec074f6f6eull; final 0x42d99eb899cb72adull -> 0x3a79925341dbd43eull
//   Random33/1/1: boundary 0xdf30a1bbb5d58c9aull -> 0x8061cfcbd5cc0e35ull; rows 0x247930d6b87cd5bcull -> 0xd94953e31987d158ull; trades 0xfde769901b66c55aull -> 0xefdda9606ab941e1ull; final 0xc868192c60426edaull -> 0x30e0e67014ac4f42ull
//   Random33/1/0: boundary 0xdf30a1bbb5d58c9aull -> 0x8061cfcbd5cc0e35ull; trades 0xfde769901b66c55aull -> 0xefdda9606ab941e1ull; final 0xc868192c60426edaull -> 0x30e0e67014ac4f42ull
//   Random35/0/1: boundary 0x684eb4d2505b91ffull -> 0xb907c4b6b9e6a115ull; rows 0x84cba2023542225full -> 0x22b184b0e4394ea8ull; trades 0x707dc61f9902c968ull -> 0x4e3cee5c31905b98ull; final 0xbf255edb33b18463ull -> 0xf40603f848cf8e81ull
//   Random35/0/0: boundary 0x684eb4d2505b91ffull -> 0xb907c4b6b9e6a115ull; trades 0x707dc61f9902c968ull -> 0x4e3cee5c31905b98ull; final 0xbf255edb33b18463ull -> 0xf40603f848cf8e81ull
//   Random35/1/1: boundary 0x8d1f357ce52cc73aull -> 0xf1bc9092f8897f0cull; rows 0xc35419e3b71d72a1ull -> 0x887a2015ab9a69cfull; trades 0x7c4d53bac102a79eull -> 0x146e7e7ca4958257ull; final 0xcf75e4251b95b3dbull -> 0x3eba668488b17683ull
//   Random35/1/0: boundary 0x8d1f357ce52cc73aull -> 0xf1bc9092f8897f0cull; trades 0x7c4d53bac102a79eull -> 0x146e7e7ca4958257ull; final 0xcf75e4251b95b3dbull -> 0x3eba668488b17683ull
//   Random36/0/1: boundary 0xfaa5c50e85c499bdull -> 0x4b213b128e9477d1ull; rows 0xf922d1039b225012ull -> 0x01ee5e48dd9c1df1ull; final 0xa591f6809a9e6bcaull -> 0x26f848c517c76c53ull
//   Random36/0/0: boundary 0xfaa5c50e85c499bdull -> 0x4b213b128e9477d1ull; final 0xa591f6809a9e6bcaull -> 0x26f848c517c76c53ull
//   Random36/1/1: boundary 0x98faab384cd75378ull -> 0x51d8af37dd3648b1ull; rows 0xb64228bd59283fceull -> 0xb68e014c1a4c2548ull; final 0x03a771bff984e0dbull -> 0x3d2538c859eb35ddull
//   Random36/1/0: boundary 0x98faab384cd75378ull -> 0x51d8af37dd3648b1ull; final 0x03a771bff984e0dbull -> 0x3d2538c859eb35ddull
//   Random42/0/1: boundary 0xf2c00d769a9dfcb9ull -> 0x3e5c0a6deef92a1cull; rows 0xe8168a5343a48c6cull -> 0xf2282dd69a37e830ull; trades 0xd7697ec775faca38ull -> 0xc755801e105be215ull; final 0x8accce661e11c179ull -> 0x837496cb44792878ull; trade_count 13 -> 15
//   Random42/0/0: boundary 0xf2c00d769a9dfcb9ull -> 0x3e5c0a6deef92a1cull; trades 0xd7697ec775faca38ull -> 0xc755801e105be215ull; final 0x8accce661e11c179ull -> 0x837496cb44792878ull; trade_count 13 -> 15
//   Random42/1/1: boundary 0xcfecbc50cec04f9full -> 0xed73f332c3746bb5ull; rows 0x60875b211edcfc7eull -> 0xb5cb38139679e0e9ull; trades 0x25bb0277fefbcdb0ull -> 0xb0b6d5d740cf1449ull; final 0x11cdbde0fa5739a2ull -> 0xf68b8ba9b6469778ull; trade_count 13 -> 15
//   Random42/1/0: boundary 0xcfecbc50cec04f9full -> 0xed73f332c3746bb5ull; trades 0x25bb0277fefbcdb0ull -> 0xb0b6d5d740cf1449ull; final 0x11cdbde0fa5739a2ull -> 0xf68b8ba9b6469778ull; trade_count 13 -> 15
//   Random43/0/1: boundary 0xde430d2c75f977baull -> 0x3c7774288f575fe6ull; rows 0xc3a79090e12f8e33ull -> 0xff4cf505d64abbf4ull; trades 0x8a290002ba9335b6ull -> 0xc95b9e5de1110db5ull; final 0x06996775dd4a059dull -> 0x613e61a5c7f230d1ull; trade_count 14 -> 13
//   Random43/0/0: boundary 0xde430d2c75f977baull -> 0x3c7774288f575fe6ull; trades 0x8a290002ba9335b6ull -> 0xc95b9e5de1110db5ull; final 0x06996775dd4a059dull -> 0x613e61a5c7f230d1ull; trade_count 14 -> 13
//   Random43/1/1: boundary 0x806d02a55e5c0905ull -> 0x4924c03539645441ull; rows 0xbea8f2a7c5108743ull -> 0x2db5b09b5104834full; trades 0x0c35e427d6c0e557ull -> 0x66fc9a2bed9f8a68ull; final 0x619db40a2e18eee0ull -> 0xd646f8b5579b1374ull; trade_count 14 -> 13
//   Random43/1/0: boundary 0x806d02a55e5c0905ull -> 0x4924c03539645441ull; trades 0x0c35e427d6c0e557ull -> 0x66fc9a2bed9f8a68ull; final 0x619db40a2e18eee0ull -> 0xd646f8b5579b1374ull; trade_count 14 -> 13
// expectation corrected (44 of 276 rows, in 13 Random scenarios) after the commits since the last harvest on 077d8158:
// 4147fcf8 and 7d0cfc5b (long weekly feeds), b9a92108 and 1ba01da1 (a reversal ends the closed side's exits and keeps
// the bracket of a resting entry on the side it opens); which commit moves which row was NOT COMPARED. Harvested by
// the generator (-DPINEFORGE_QUIET_BAR_HARVEST) on a cloud build of 1ba01da1. Moved: boundary 44, rows digest 22 (the
// recording-on runs), trades digest 22, final hash 38, boundary_count 8, trade_count 12, row_count 0 (the other
// 232 rows are byte-identical):
//   Random04/0/1: boundary 0x07fc4452f7bc63c2ull -> 0xeefdf4c5f9f3d552ull; rows 0xd681880f836df259ull -> 0xfd5309002d708de8ull; final 0xd449482a5da32399ull -> 0x3f06779a4feeffbfull
//   Random04/0/0: boundary 0x07fc4452f7bc63c2ull -> 0xeefdf4c5f9f3d552ull; final 0xd449482a5da32399ull -> 0x3f06779a4feeffbfull
//   Random04/1/1: boundary 0x935576a221e5738cull -> 0x0ca80e8daaef555eull; rows 0xed32d747f1a1502cull -> 0x073287b1a4b91ff5ull; final 0x14feebff1c58d33eull -> 0x6cfa19ce21d79028ull
//   Random04/1/0: boundary 0x935576a221e5738cull -> 0x0ca80e8daaef555eull; final 0x14feebff1c58d33eull -> 0x6cfa19ce21d79028ull
//   Random05/1/1: boundary 0xc3e6bb0ae4811b11ull -> 0xe5780452b4674218ull; rows 0x184e868dd3ea923full -> 0x10b76551d02caedcull
//   Random05/1/0: boundary 0xc3e6bb0ae4811b11ull -> 0xe5780452b4674218ull
//   Random08/0/1: boundary 0xe9c82c3f03e574e3ull -> 0x720824b391d117cbull; rows 0x6f1f1b495bab6386ull -> 0x918ca1ad28285c3eull; trades 0xed33a299c79b5cc8ull -> 0x7c499aef8779f27full; final 0x80e3e70b6c9da4b9ull -> 0x03c08393c532caa7ull; boundary_count 90 -> 89; trade_count 23 -> 22
//   Random08/0/0: boundary 0xe9c82c3f03e574e3ull -> 0x720824b391d117cbull; trades 0xed33a299c79b5cc8ull -> 0x7c499aef8779f27full; final 0x80e3e70b6c9da4b9ull -> 0x03c08393c532caa7ull; boundary_count 90 -> 89; trade_count 23 -> 22
//   Random08/1/1: boundary 0x0d21200e5dd7d359ull -> 0x9d37d1cb690d0c02ull; rows 0xa1ff09be042f9bcaull -> 0x43e5f1e789266c92ull; trades 0x7ef7b43446e79c94ull -> 0xe0c0cf797b6f9949ull; final 0xaa9e12af8a99b30aull -> 0xdc3128069d7af835ull
//   Random08/1/0: boundary 0x0d21200e5dd7d359ull -> 0x9d37d1cb690d0c02ull; trades 0x7ef7b43446e79c94ull -> 0xe0c0cf797b6f9949ull; final 0xaa9e12af8a99b30aull -> 0xdc3128069d7af835ull
//   Random12/0/1: boundary 0x28d4d7ab444906b1ull -> 0xb433974ea7532116ull; rows 0x92318cf50ccc54b7ull -> 0x62d4f02e0c876a12ull
//   Random12/0/0: boundary 0x28d4d7ab444906b1ull -> 0xb433974ea7532116ull
//   Random12/1/1: boundary 0x97d8462ed818d978ull -> 0x1e850c93e10db720ull; rows 0xddda870ac1b2d014ull -> 0xd12080d9c7358d18ull
//   Random12/1/0: boundary 0x97d8462ed818d978ull -> 0x1e850c93e10db720ull
//   Random18/0/1: boundary 0x0d5816f053d73aeaull -> 0x53e797f5a68e5befull; rows 0x470ab0058e200a48ull -> 0xf64493f8efe729b2ull; trades 0x0e5cec57add7d973ull -> 0xd8b1ce3cab1f5711ull; final 0xf5ac675303c8a09full -> 0xce921b506ee32752ull; boundary_count 73 -> 75; trade_count 8 -> 9
//   Random18/0/0: boundary 0x0d5816f053d73aeaull -> 0x53e797f5a68e5befull; trades 0x0e5cec57add7d973ull -> 0xd8b1ce3cab1f5711ull; final 0xf5ac675303c8a09full -> 0xce921b506ee32752ull; boundary_count 73 -> 75; trade_count 8 -> 9
//   Random19/0/1: boundary 0xdaee39f9d616305dull -> 0x3e0cc5e0c08ddaedull; rows 0xe35691798530f24dull -> 0x1da14c2d252dab93ull; final 0x0f560be8eeac5ef1ull -> 0x2fb4637b0be4c0ddull
//   Random19/0/0: boundary 0xdaee39f9d616305dull -> 0x3e0cc5e0c08ddaedull; final 0x0f560be8eeac5ef1ull -> 0x2fb4637b0be4c0ddull
//   Random19/1/1: boundary 0xcacf8edd56474d22ull -> 0x96051ddd52c2a248ull; rows 0x5e27c02d7ad7f195ull -> 0x75cb85c9c4f4b5d1ull; final 0xb24094df1d56e2ddull -> 0xafc7e4ba2802de98ull
//   Random19/1/0: boundary 0xcacf8edd56474d22ull -> 0x96051ddd52c2a248ull; final 0xb24094df1d56e2ddull -> 0xafc7e4ba2802de98ull
//   Random21/0/1: boundary 0xe9c77424dace6684ull -> 0x81371a3b27a05013ull; rows 0x6e46a7afe2d275c2ull -> 0xccebb2451bc944c2ull; trades 0x5770c22e57132353ull -> 0x90f606000370fe62ull; final 0xc83740363a304e77ull -> 0x1e7fc81ff0450a18ull
//   Random21/0/0: boundary 0xe9c77424dace6684ull -> 0x81371a3b27a05013ull; trades 0x5770c22e57132353ull -> 0x90f606000370fe62ull; final 0xc83740363a304e77ull -> 0x1e7fc81ff0450a18ull
//   Random21/1/1: boundary 0x8feaf3680408c553ull -> 0xbba7fcc9a325c146ull; rows 0xe40ee9b0d31304b6ull -> 0x37a65fd2d57aa320ull; trades 0x18bb6111e044d6b7ull -> 0x67d60b5689dff049ull; final 0x6df7f28f32e2abb5ull -> 0x289f57abfc80d534ull
//   Random21/1/0: boundary 0x8feaf3680408c553ull -> 0xbba7fcc9a325c146ull; trades 0x18bb6111e044d6b7ull -> 0x67d60b5689dff049ull; final 0x6df7f28f32e2abb5ull -> 0x289f57abfc80d534ull
//   Random33/0/1: boundary 0x466cb1bcc7faae40ull -> 0x1d879028c6adc4f3ull; rows 0x1e464c611d63bb00ull -> 0xb1d224fdc940d5f5ull; final 0x3a79925341dbd43eull -> 0x0e5356d94869b440ull
//   Random33/0/0: boundary 0x466cb1bcc7faae40ull -> 0x1d879028c6adc4f3ull; final 0x3a79925341dbd43eull -> 0x0e5356d94869b440ull
//   Random35/0/1: boundary 0xb907c4b6b9e6a115ull -> 0xc3086763f6e91119ull; rows 0x22b184b0e4394ea8ull -> 0xf894599f063a0031ull; trades 0x4e3cee5c31905b98ull -> 0xb1e5e7c27da87557ull; final 0xf40603f848cf8e81ull -> 0xc002d7b806b66e8bull; trade_count 21 -> 20
//   Random35/0/0: boundary 0xb907c4b6b9e6a115ull -> 0xc3086763f6e91119ull; trades 0x4e3cee5c31905b98ull -> 0xb1e5e7c27da87557ull; final 0xf40603f848cf8e81ull -> 0xc002d7b806b66e8bull; trade_count 21 -> 20
//   Random35/1/1: boundary 0xf1bc9092f8897f0cull -> 0x7876e906dfaeb1d1ull; rows 0x887a2015ab9a69cfull -> 0x63a3acd5ef9512b4ull; trades 0x146e7e7ca4958257ull -> 0xc7485b150ea50d95ull; final 0x3eba668488b17683ull -> 0x8f2c95649cf215f0ull; trade_count 21 -> 22
//   Random35/1/0: boundary 0xf1bc9092f8897f0cull -> 0x7876e906dfaeb1d1ull; trades 0x146e7e7ca4958257ull -> 0xc7485b150ea50d95ull; final 0x3eba668488b17683ull -> 0x8f2c95649cf215f0ull; trade_count 21 -> 22
//   Random36/0/1: boundary 0x4b213b128e9477d1ull -> 0x7be699b6f2f3f17aull; rows 0x01ee5e48dd9c1df1ull -> 0xdd77c88f59bb0ba4ull; final 0x26f848c517c76c53ull -> 0xbcf1aa1226cdb750ull
//   Random36/0/0: boundary 0x4b213b128e9477d1ull -> 0x7be699b6f2f3f17aull; final 0x26f848c517c76c53ull -> 0xbcf1aa1226cdb750ull
//   Random40/0/1: boundary 0xffd18b8d2355c102ull -> 0x6733a3c8361d4881ull; rows 0xce1dd169146ba48bull -> 0x691c197722d3bf38ull; trades 0xfa904a6a264aca64ull -> 0x4e6e4b20553deff4ull; final 0x77219675e4587a6bull -> 0x12e2c0f4c1fcfa5eull; boundary_count 77 -> 78
//   Random40/0/0: boundary 0xffd18b8d2355c102ull -> 0x6733a3c8361d4881ull; trades 0xfa904a6a264aca64ull -> 0x4e6e4b20553deff4ull; final 0x77219675e4587a6bull -> 0x12e2c0f4c1fcfa5eull; boundary_count 77 -> 78
//   Random40/1/1: boundary 0x6e12d95d8b512a32ull -> 0x7cd6b73942e8739cull; rows 0x1b5fb2e78e77e823ull -> 0x5f52bdb4bdf24ee7ull; trades 0x457989fe6088f21cull -> 0x0c92b306884a6d08ull; final 0x4359740a1325bb88ull -> 0xf5bade10785f41c3ull; boundary_count 78 -> 79
//   Random40/1/0: boundary 0x6e12d95d8b512a32ull -> 0x7cd6b73942e8739cull; trades 0x457989fe6088f21cull -> 0x0c92b306884a6d08ull; final 0x4359740a1325bb88ull -> 0xf5bade10785f41c3ull; boundary_count 78 -> 79
//   Random43/0/1: boundary 0x3c7774288f575fe6ull -> 0xaf42b283b7bdc332ull; rows 0xff4cf505d64abbf4ull -> 0x14aef99cef03c3ffull; trades 0xc95b9e5de1110db5ull -> 0x8a290002ba9335b6ull; final 0x613e61a5c7f230d1ull -> 0x8400600e16856c1eull; trade_count 13 -> 14
//   Random43/0/0: boundary 0x3c7774288f575fe6ull -> 0xaf42b283b7bdc332ull; trades 0xc95b9e5de1110db5ull -> 0x8a290002ba9335b6ull; final 0x613e61a5c7f230d1ull -> 0x8400600e16856c1eull; trade_count 13 -> 14
//   Random43/1/1: boundary 0x4924c03539645441ull -> 0x88dce53fe9fa0c41ull; rows 0x2db5b09b5104834full -> 0x0c5d29c3b42e315eull; trades 0x66fc9a2bed9f8a68ull -> 0x0c35e427d6c0e557ull; final 0xd646f8b5579b1374ull -> 0x377c609fc4da4007ull; trade_count 13 -> 14
//   Random43/1/0: boundary 0x4924c03539645441ull -> 0x88dce53fe9fa0c41ull; trades 0x66fc9a2bed9f8a68ull -> 0x0c35e427d6c0e557ull; final 0xd646f8b5579b1374ull -> 0x377c609fc4da4007ull; trade_count 13 -> 14
//   Random45/0/1: boundary 0x1d02415bbcde15cbull -> 0xb6392cd2217da629ull; rows 0xe68f560e2715f063ull -> 0x26b63217b7637aa2ull; final 0x8ddb567160848c9dull -> 0xba9e7141ed6e8a84ull
//   Random45/0/0: boundary 0x1d02415bbcde15cbull -> 0xb6392cd2217da629ull; final 0x8ddb567160848c9dull -> 0xba9e7141ed6e8a84ull
//   Random45/1/1: boundary 0x6a8b2fd23b063827ull -> 0x2a1db551c125db4bull; rows 0x6d1f7cd062f83ff3ull -> 0x1873bccd784ca525ull; final 0xcf704f58b174a08dull -> 0xb8b16d27afb302c6ull
//   Random45/1/0: boundary 0x6a8b2fd23b063827ull -> 0x2a1db551c125db4bull; final 0xcf704f58b174a08dull -> 0xb8b16d27afb302c6ull
// expectation corrected (pyramiding records without a declared quantity step, 28 of 276 rows), because such a run keeps the
// records and folds them once a close books one out of fill order. CalcOnFills also admits one more entry in each run (trades
// 8 -> 9 and 6 -> 7): the tree without the rule books the same trades when the run declares a step of 0.01. The other 24 rows
// keep their trades and counts; the four Random45 rows also end with other records, so their final hash moves. Harvested on
// 5bf6affa:
//   CalcOnFills/0/1: boundary 0x3a968e0edc699da3ull -> 0x755ff62dec83f204ull; rows 0x3fe5245f3a1253b1ull -> 0x2da5be144331a149ull; trades 0xddcf84c49adba0d9ull -> 0x9a1873a3c693b840ull; final 0xe7fa124c855a3935ull -> 0xbd294ee859c100b5ull; boundary_count 55 -> 57; trade_count 8 -> 9
//   CalcOnFills/0/0: boundary 0x3a968e0edc699da3ull -> 0x755ff62dec83f204ull; trades 0xddcf84c49adba0d9ull -> 0x9a1873a3c693b840ull; final 0xe7fa124c855a3935ull -> 0xbd294ee859c100b5ull; boundary_count 55 -> 57; trade_count 8 -> 9
//   CalcOnFills/1/1: boundary 0xc4b4afa931b8a134ull -> 0x1e11dd413c596b79ull; rows 0x172ebcf2cbea1bbfull -> 0x638262dada172783ull; trades 0xa16d17de4933efdaull -> 0x23b20df8014748c4ull; final 0x5ad5486c4c304ed0ull -> 0x7f01580c1ff5f281ull; boundary_count 52 -> 54; trade_count 6 -> 7
//   CalcOnFills/1/0: boundary 0xc4b4afa931b8a134ull -> 0x1e11dd413c596b79ull; trades 0xa16d17de4933efdaull -> 0x23b20df8014748c4ull; final 0x5ad5486c4c304ed0ull -> 0x7f01580c1ff5f281ull; boundary_count 52 -> 54; trade_count 6 -> 7
//   Random03/0/1: boundary 0x3638a4b322a9ba48ull -> 0xdd848e47d749b219ull; rows 0x1dc733e038819215ull -> 0x8de881e198fe88d4ull
//   Random03/0/0: boundary 0x3638a4b322a9ba48ull -> 0xdd848e47d749b219ull
//   Random03/1/1: boundary 0x68df08cead28b011ull -> 0x3e5c1a4a0552674aull; rows 0x4e30c27aeaa4a992ull -> 0xcf22f37ee32bf973ull
//   Random03/1/0: boundary 0x68df08cead28b011ull -> 0x3e5c1a4a0552674aull
//   Random04/0/1: boundary 0xeefdf4c5f9f3d552ull -> 0x3a2e56346db570edull; rows 0xfd5309002d708de8ull -> 0xb5133237ce7dca72ull
//   Random04/0/0: boundary 0xeefdf4c5f9f3d552ull -> 0x3a2e56346db570edull
//   Random04/1/1: boundary 0x0ca80e8daaef555eull -> 0x9a041fa5d23bf6ebull; rows 0x073287b1a4b91ff5ull -> 0x66d2bbdecb33e073ull
//   Random04/1/0: boundary 0x0ca80e8daaef555eull -> 0x9a041fa5d23bf6ebull
//   Random10/0/1: boundary 0x41e17541bd5394c0ull -> 0x895ad68d49f201d7ull; rows 0x7951d71a127c9007ull -> 0xa50d5cc113b936ceull
//   Random10/0/0: boundary 0x41e17541bd5394c0ull -> 0x895ad68d49f201d7ull
//   Random10/1/1: boundary 0x0a03e5b7d8c1cf08ull -> 0x8a6ba173e040dcf0ull; rows 0xd4e373ff2bb47869ull -> 0x4fffcb4faec6e0ecull
//   Random10/1/0: boundary 0x0a03e5b7d8c1cf08ull -> 0x8a6ba173e040dcf0ull
//   Random24/0/1: boundary 0xe0b23373f130ac6aull -> 0xc69ccfdc2a56879cull; rows 0x04d4133db8582451ull -> 0x7f21b0ab21699b46ull
//   Random24/0/0: boundary 0xe0b23373f130ac6aull -> 0xc69ccfdc2a56879cull
//   Random24/1/1: boundary 0x1399be76e0f648d7ull -> 0x3913803422f616f7ull; rows 0xbd6d810dac156dddull -> 0x558ae513633974eeull
//   Random24/1/0: boundary 0x1399be76e0f648d7ull -> 0x3913803422f616f7ull
//   Random40/0/1: boundary 0x6733a3c8361d4881ull -> 0x437db51f954d37f4ull; rows 0x691c197722d3bf38ull -> 0xd61f750bed22a8f5ull
//   Random40/0/0: boundary 0x6733a3c8361d4881ull -> 0x437db51f954d37f4ull
//   Random40/1/1: boundary 0x7cd6b73942e8739cull -> 0x6ae2445ee9130cd6ull
//   Random40/1/0: boundary 0x7cd6b73942e8739cull -> 0x6ae2445ee9130cd6ull
//   Random45/0/1: boundary 0xb6392cd2217da629ull -> 0x22e808b0bfa8b124ull; rows 0x26b63217b7637aa2ull -> 0x9ebb4e61a0096913ull; final 0xba9e7141ed6e8a84ull -> 0xc22481557c6e1dc9ull
//   Random45/0/0: boundary 0xb6392cd2217da629ull -> 0x22e808b0bfa8b124ull; final 0xba9e7141ed6e8a84ull -> 0xc22481557c6e1dc9ull
//   Random45/1/1: boundary 0x2a1db551c125db4bull -> 0xc312df17771e754full; rows 0x1873bccd784ca525ull -> 0x534db155f1164278ull; final 0xb8b16d27afb302c6ull -> 0xd79fde8123ee237full
//   Random45/1/0: boundary 0x2a1db551c125db4bull -> 0xc312df17771e754full; final 0xb8b16d27afb302c6ull -> 0xd79fde8123ee237full
// expectation corrected (entry records for every declared quantity step, 28 of 276 rows, in 7 Random scenarios), because a run
// that declares a step of 0.25 now keeps and folds the FIFO entry records too. The rows hold their trades and counts, except
// that Random27 with the magnifier admits one more entry (trades 21 -> 22): the tree without the rule books the same 22 trades
// when that run declares a step of 0.01. The records move the boundary and rows digests, and the final hash of 4 scenarios.
// The tree before the rule passes the table above. Harvested on e56ebcaa:
//   Random09/0/0: boundary 0x26f5ebe03f90d9ddull -> 0x0dbf4f41ac5f5dcaull
//   Random09/0/1: boundary 0x26f5ebe03f90d9ddull -> 0x0dbf4f41ac5f5dcaull; rows 0x329e1aae417aa455ull -> 0xedffae4394893363ull
//   Random09/1/0: boundary 0x50f419dac7461356ull -> 0x6e5c2dfcd6ccc276ull
//   Random09/1/1: boundary 0x50f419dac7461356ull -> 0x6e5c2dfcd6ccc276ull; rows 0x959ba5ef082b2cc6ull -> 0x040058505231f4abull
//   Random13/0/0: boundary 0x16e309e042522460ull -> 0x723c8fd8614f55f8ull; final 0x8a21131ce2bbbe8full -> 0xade4ec1a640600d9ull
//   Random13/0/1: boundary 0x16e309e042522460ull -> 0x723c8fd8614f55f8ull; rows 0xd5e51baefdd5abf9ull -> 0xded5590c60c28047ull; final 0x8a21131ce2bbbe8full -> 0xade4ec1a640600d9ull
//   Random13/1/0: boundary 0x4050ffbe36530bdaull -> 0x7a88bb2714caecb7ull; final 0xf81df69429c3f274ull -> 0x3868f29494795274ull
//   Random13/1/1: boundary 0x4050ffbe36530bdaull -> 0x7a88bb2714caecb7ull; rows 0xba9b055a8f04e1c6ull -> 0xdbbb80e79328eae1ull; final 0xf81df69429c3f274ull -> 0x3868f29494795274ull
//   Random14/0/0: boundary 0x4c0c218ed1bf96baull -> 0xfe34acea1adf1a62ull
//   Random14/0/1: boundary 0x4c0c218ed1bf96baull -> 0xfe34acea1adf1a62ull; rows 0xcb087dec5418c5d1ull -> 0x73fd474c273da61full
//   Random14/1/0: boundary 0x548037fb609eb2aeull -> 0xbe7e55af918d9875ull
//   Random14/1/1: boundary 0x548037fb609eb2aeull -> 0xbe7e55af918d9875ull; rows 0x07790a17f6750c62ull -> 0x4bd1bde4f17aef71ull
//   Random19/0/0: boundary 0x3e0cc5e0c08ddaedull -> 0x20fcacbd1447428aull
//   Random19/0/1: boundary 0x3e0cc5e0c08ddaedull -> 0x20fcacbd1447428aull; rows 0x1da14c2d252dab93ull -> 0xa08109f295f4ac63ull
//   Random19/1/0: boundary 0x96051ddd52c2a248ull -> 0x8e4ca628ae012375ull
//   Random19/1/1: boundary 0x96051ddd52c2a248ull -> 0x8e4ca628ae012375ull; rows 0x75cb85c9c4f4b5d1ull -> 0xde8089eb9bb8741bull
//   Random27/0/0: boundary 0x4f5ee466a2a3c7fbull -> 0x37f2ce1cf0a4cb26ull; final 0x67fd765290adddd6ull -> 0xb09f5cbd6e3ad9d3ull
//   Random27/0/1: boundary 0x4f5ee466a2a3c7fbull -> 0x37f2ce1cf0a4cb26ull; rows 0x7e141fb9047e5c66ull -> 0x3cf05a1a18aa6571ull; final 0x67fd765290adddd6ull -> 0xb09f5cbd6e3ad9d3ull
//   Random27/1/0: boundary 0x573b909d2c347e2aull -> 0x37c603fc7edb2f5eull; trades 0x4207e62ad16dcaceull -> 0x55ed4a12906153b7ull; final 0x6ec0dc2343024d33ull -> 0xbf8260719a746678ull
//   Random27/1/1: boundary 0x573b909d2c347e2aull -> 0x37c603fc7edb2f5eull; rows 0xeb105b627c5d1e0aull -> 0xb6a10f2cdd48aed5ull; trades 0x4207e62ad16dcaceull -> 0x55ed4a12906153b7ull; final 0x6ec0dc2343024d33ull -> 0xbf8260719a746678ull
//   Random35/0/0: boundary 0xc3086763f6e91119ull -> 0xef3922b2dfcc8e6cull; final 0xc002d7b806b66e8bull -> 0xd38a7850a4aa9e61ull
//   Random35/0/1: boundary 0xc3086763f6e91119ull -> 0xef3922b2dfcc8e6cull; rows 0xf894599f063a0031ull -> 0xbb21b040f29df241ull; final 0xc002d7b806b66e8bull -> 0xd38a7850a4aa9e61ull
//   Random35/1/0: boundary 0x7876e906dfaeb1d1ull -> 0x79641d2fb28dba94ull; final 0x8f2c95649cf215f0ull -> 0x2716f24d9de83178ull
//   Random35/1/1: boundary 0x7876e906dfaeb1d1ull -> 0x79641d2fb28dba94ull; rows 0x63a3acd5ef9512b4ull -> 0x8d04321ce64b24baull; final 0x8f2c95649cf215f0ull -> 0x2716f24d9de83178ull
//   Random39/0/0: boundary 0xfe3eda28d6805fb4ull -> 0x00d87cd01624717dull; final 0x40c74b4011bc8119ull -> 0xe06c2b6f0980029cull
//   Random39/0/1: boundary 0xfe3eda28d6805fb4ull -> 0x00d87cd01624717dull; rows 0x5af566d8c6865e72ull -> 0xf996929b13ad8461ull; final 0x40c74b4011bc8119ull -> 0xe06c2b6f0980029cull
//   Random39/1/0: boundary 0xc192416ef10481a6ull -> 0xb0f12810846e3b1cull; final 0xe8f2b1c740d70df1ull -> 0x4be0d1a564a3689full
//   Random39/1/1: boundary 0xc192416ef10481a6ull -> 0xb0f12810846e3b1cull; rows 0x34c3f838a40112b5ull -> 0xb5e86c88d3a7a1dcull; final 0xe8f2b1c740d70df1ull -> 0x4be0d1a564a3689full
// expectation corrected (a market entry after a full close on one bar, 2 of 276 rows, in 1 scenario without the magnifier):
// Random32 moves with the entry that a close-first batch sizes from flat and keeps its trades and counts. The builds of the
// other same-bar fixes of this branch move no row. Harvested on 703795a1:
//   Random32/0/0: boundary 0xe79349c7cc028cd7ull -> 0xfc687836b35c8068ull; final 0x26347cd58289765cull -> 0xbe01756b9b9e4a97ull
//   Random32/0/1: boundary 0xe79349c7cc028cd7ull -> 0xfc687836b35c8068ull; rows 0x370d9af98d4cf783ull -> 0x0ded3c8420d4149bull; final 0x26347cd58289765cull -> 0xbe01756b9b9e4a97ull
// expectation corrected (T4's merged adapter members, kPinned, 653 of 1932 values), because the merged adapter members changed the measured boundary, recording and trade observations: the trades of Random21, Random37 and Random42 move with #1128 (an exit withdrawn at a full close), those of Random11, Random17 and Random34 with #1204 (the strategy.risk fixes); every other moved value is a hash fold of #1196, #1201, #1204 or #1178.
//   0x1f49eef7cc90fe06ull -> 0x9691dba06920359cull
//   0x4ade06ba07417135ull -> 0x2a8e80c828c98e41ull
//   0xdd88c7d6e7683106ull -> 0xa8f53966f54745b0ull
//   0x1f49eef7cc90fe06ull -> 0x9691dba06920359cull
//   0xdd88c7d6e7683106ull -> 0xa8f53966f54745b0ull
//   0x890fd92ed5469940ull -> 0x5e0bb717082fb6abull
//   0xe327e93896484e9bull -> 0x162f66bfe8e153e8ull
//   0x3bcd0b1acf5bb17eull -> 0xea1e499c994e94a8ull
//   0x890fd92ed5469940ull -> 0x5e0bb717082fb6abull
//   0x3bcd0b1acf5bb17eull -> 0xea1e499c994e94a8ull
//   0xce1a0f6dc8357cf2ull -> 0x150830961412d053ull
//   0x2f62a170a272f2faull -> 0xb3ab66c1572b1f67ull
//   0xcfee53698a1301c9ull -> 0x48f72fdd0a98b93bull
//   0xce1a0f6dc8357cf2ull -> 0x150830961412d053ull
//   0xcfee53698a1301c9ull -> 0x48f72fdd0a98b93bull
//   0xcdc91dfa87ed11b2ull -> 0x59c813a54359bf22ull
//   0x5a4213f6dc2f58d3ull -> 0x12fc1fce4ee14ba9ull
//   0x73594c3bb90942e0ull -> 0x6b349f0542294f76ull
//   0xcdc91dfa87ed11b2ull -> 0x59c813a54359bf22ull
//   0x73594c3bb90942e0ull -> 0x6b349f0542294f76ull
//   0xbb46b9dbfe35141eull -> 0x970b3731745d1c0aull
//   0x5ecc48c7a18a51baull -> 0x5c306f639c17cb6cull
//   0x1fcc860e55694216ull -> 0xa2342aab5643bd80ull
//   0xbb46b9dbfe35141eull -> 0x970b3731745d1c0aull
//   0x1fcc860e55694216ull -> 0xa2342aab5643bd80ull
//   0x87b0dbe57baab2ddull -> 0xa8163b57d6f74d8dull
//   0x5b3a486a3fe4f377ull -> 0xdb2a34a1ebbb3d0full
//   0x3dd2c562dff77769ull -> 0x5419f060c0c2b43aull
//   0x87b0dbe57baab2ddull -> 0xa8163b57d6f74d8dull
//   0x3dd2c562dff77769ull -> 0x5419f060c0c2b43aull
//   0x63283b332eba25f8ull -> 0x492d192e9755bc18ull
//   0x91767a63854898a8ull -> 0x845a7d366ddacc00ull
//   0xfe54281de5e0ec85ull -> 0xb20bdca355125bdfull
//   0x63283b332eba25f8ull -> 0x492d192e9755bc18ull
//   0xfe54281de5e0ec85ull -> 0xb20bdca355125bdfull
//   0xfbd2bc1aa8fc09b6ull -> 0x479ce795be46e443ull
//   0x0ad15c0b4d1cc45dull -> 0x1e57490138684b49ull
//   0x4447f1751cd95385ull -> 0xc615469058c55343ull
//   0xfbd2bc1aa8fc09b6ull -> 0x479ce795be46e443ull
//   0x4447f1751cd95385ull -> 0xc615469058c55343ull
//   0x39b2ef64688f856dull -> 0xacf01c0801401a66ull
//   0xdab1dd7a93fc2bb8ull -> 0xaff88a3ed23528a1ull
//   0x2d55573c5c316ff3ull -> 0x3f483c7e690194ddull
//   0x39b2ef64688f856dull -> 0xacf01c0801401a66ull
//   0x2d55573c5c316ff3ull -> 0x3f483c7e690194ddull
//   0x1953558d75da8af6ull -> 0x0f7a3cd7f6697263ull
//   0x78c5b1493e7ca7cbull -> 0x280c2ddfc517a505ull
//   0x992ab2fac5bb2d0aull -> 0x5e46a7b448e83f48ull
//   0x1953558d75da8af6ull -> 0x0f7a3cd7f6697263ull
//   0x992ab2fac5bb2d0aull -> 0x5e46a7b448e83f48ull
//   0x401c9154660d0bb3ull -> 0x2485c2476fc0850eull
//   0xb677ae72c15b2536ull -> 0x1c732ba2921c6a59ull
//   0x8bafbd7eda6eee4full -> 0x113dad51684e2c21ull
//   0x401c9154660d0bb3ull -> 0x2485c2476fc0850eull
//   0x8bafbd7eda6eee4full -> 0x113dad51684e2c21ull
//   0xf1d1529bd09fb6beull -> 0x99c2c81dac817df4ull
//   0xf2e75f3b20ba3acaull -> 0x7e6461a4e5547d59ull
//   0xfea5d26a32140ceeull -> 0x9c321783c376df84ull
//   0xf1d1529bd09fb6beull -> 0x99c2c81dac817df4ull
//   0xfea5d26a32140ceeull -> 0x9c321783c376df84ull
//   0x7121eb2b13387877ull -> 0xf00deeb275317181ull
//   0x91ce589eb6e1b2f2ull -> 0x4f061a9267aba549ull
//   0x947de5d833d05386ull -> 0xf6beb2feba99f484ull
//   0x7121eb2b13387877ull -> 0xf00deeb275317181ull
//   0x947de5d833d05386ull -> 0xf6beb2feba99f484ull
//   0x936ab07e1dface59ull -> 0x006a91c6da0f4135ull
//   0xf5fd55b693e9b3cfull -> 0xf9a4215c554c02ecull
//   0xe3b142e219dd714eull -> 0x081064684ebc79b4ull
//   0x936ab07e1dface59ull -> 0x006a91c6da0f4135ull
//   0xe3b142e219dd714eull -> 0x081064684ebc79b4ull
//   0x755ff62dec83f204ull -> 0x79b711eda530d1bbull
//   0x2da5be144331a149ull -> 0xe6b002a743f1b6b1ull
//   0xbd294ee859c100b5ull -> 0xe9ca696795262d8eull
//   0x755ff62dec83f204ull -> 0x79b711eda530d1bbull
//   0xbd294ee859c100b5ull -> 0xe9ca696795262d8eull
//   0x1e11dd413c596b79ull -> 0x93d75f2cebd4a628ull
//   0x638262dada172783ull -> 0xea50656af146026cull
//   0x7f01580c1ff5f281ull -> 0x7678108d60399652ull
//   0x1e11dd413c596b79ull -> 0x93d75f2cebd4a628ull
//   0x7f01580c1ff5f281ull -> 0x7678108d60399652ull
//   0xe311b0f269592f14ull -> 0xba41af90f77a3b59ull
//   0x9c865140103e190bull -> 0xdc642dfdc4edfe78ull
//   0x2a96a5b9bf581352ull -> 0xa58a90f7e7a44b01ull
//   0xe311b0f269592f14ull -> 0xba41af90f77a3b59ull
//   0x2a96a5b9bf581352ull -> 0xa58a90f7e7a44b01ull
//   0xe3a4863be552c280ull -> 0x1428e05328028f23ull
//   0x6a2fab3b0bfde95dull -> 0x18b42885a1ba4c31ull
//   0x11fc36f80dc0bf76ull -> 0x5b13e7848c48a265ull
//   0xe3a4863be552c280ull -> 0x1428e05328028f23ull
//   0x11fc36f80dc0bf76ull -> 0x5b13e7848c48a265ull
//   0x75195f5db9f31d94ull -> 0x85ade4bb6f560643ull
//   0x4e35cf4bfeffd1dfull -> 0x122180fe065b63aaull
//   0x8cced953de2d38d4ull -> 0xf18c1b35e391b05aull
//   0x75195f5db9f31d94ull -> 0x85ade4bb6f560643ull
//   0x8cced953de2d38d4ull -> 0xf18c1b35e391b05aull
//   0x1602c261bf5560f6ull -> 0x6c1a59f715196be0ull
//   0x1c609b8c49cabd26ull -> 0x955a2d6d2e3f6b28ull
//   0x7263b941668e6041ull -> 0xb375cb362dbe759full
//   0x1602c261bf5560f6ull -> 0x6c1a59f715196be0ull
//   0x7263b941668e6041ull -> 0xb375cb362dbe759full
//   0xa83d5385bf06dc20ull -> 0x045c4692fcb56bb4ull
//   0x610f864a03908694ull -> 0xfa4fd5078614c8f7ull
//   0x23fa4ac1820009d2ull -> 0xdfdadd5a924198e5ull
//   0xa83d5385bf06dc20ull -> 0x045c4692fcb56bb4ull
//   0x23fa4ac1820009d2ull -> 0xdfdadd5a924198e5ull
//   0xfb12c9265bac027cull -> 0x7cad0bd08a74f1cfull
//   0x360361d18bbc6412ull -> 0xa6aedfbaa9336ca1ull
//   0x7a02d2cf39877655ull -> 0x1e26cb721752c682ull
//   0xfb12c9265bac027cull -> 0x7cad0bd08a74f1cfull
//   0x7a02d2cf39877655ull -> 0x1e26cb721752c682ull
//   0x2ce015b9eef780a6ull -> 0xc531ecbdbb05b11aull
//   0x3c77651a4ee51f6full -> 0x838037c091a48e6bull
//   0xb1673ce8cc378cb1ull -> 0x8b911fa30167180full
//   0x2ce015b9eef780a6ull -> 0xc531ecbdbb05b11aull
//   0xb1673ce8cc378cb1ull -> 0x8b911fa30167180full
//   0x7684da1ab2140563ull -> 0x76a3c34ae9452d6cull
//   0x5e1d0af8740f91b0ull -> 0x086e4629512507dbull
//   0x838f899566de6ae7ull -> 0xca561f33aaf1b129ull
//   0x7684da1ab2140563ull -> 0x76a3c34ae9452d6cull
//   0x838f899566de6ae7ull -> 0xca561f33aaf1b129ull
//   0x8556b461fb390181ull -> 0x2fd870e4a781803bull
//   0x989d55a995890ec3ull -> 0xccf4b0ac04b1b580ull
//   0x57f3fa2832a5eadfull -> 0x90295af255a7d14cull
//   0x8556b461fb390181ull -> 0x2fd870e4a781803bull
//   0x57f3fa2832a5eadfull -> 0x90295af255a7d14cull
//   0xbd436cf2f9d51e8cull -> 0x3e8f790a9224f888ull
//   0x917d360c30995672ull -> 0x505e3af58b2691cdull
//   0x3adbc0d46fec4ec2ull -> 0x77c7dda01924c229ull
//   0xbd436cf2f9d51e8cull -> 0x3e8f790a9224f888ull
//   0x3adbc0d46fec4ec2ull -> 0x77c7dda01924c229ull
//   0x8bf29d2d1c339679ull -> 0xb365b6215529a18aull
//   0x69d30877c39c57c1ull -> 0x040869a9cca79cf8ull
//   0x1fd441392228e226ull -> 0xa01b85882d6ac0e8ull
//   0x8bf29d2d1c339679ull -> 0xb365b6215529a18aull
//   0x1fd441392228e226ull -> 0xa01b85882d6ac0e8ull
//   0xa996528e21bdfaf9ull -> 0x4b117fcc9b1df0f7ull
//   0x8bd8eee2d83695ffull -> 0x93b47f21e3e04dc6ull
//   0xfd84e3280ffa9604ull -> 0xf077c9f28af89dabull
//   0xa996528e21bdfaf9ull -> 0x4b117fcc9b1df0f7ull
//   0xfd84e3280ffa9604ull -> 0xf077c9f28af89dabull
//   0x0b7df4303d543aafull -> 0x1fe751298e9b471cull
//   0xa638df971aa5eee7ull -> 0x29453efad32b937cull
//   0x4e3b226edb91f9d6ull -> 0x9afabb1af382e75dull
//   0x0b7df4303d543aafull -> 0x1fe751298e9b471cull
//   0x4e3b226edb91f9d6ull -> 0x9afabb1af382e75dull
//   0xd652e793b92f3de2ull -> 0xd7f9bc325b955c73ull
//   0xa0a36c47f2208f8cull -> 0xec493027ac4cc3fbull
//   0xb63499f4ae733952ull -> 0xee580c770c473fa1ull
//   0xd652e793b92f3de2ull -> 0xd7f9bc325b955c73ull
//   0xb63499f4ae733952ull -> 0xee580c770c473fa1ull
//   0xbf74d64dd75fb09aull -> 0xd8e78b56cdde4e44ull
//   0xcce8afaa92327b01ull -> 0x62d6849e8909668aull
//   0x7bdeb8440d39fc09ull -> 0x9a785fe3177b109eull
//   0xbf74d64dd75fb09aull -> 0xd8e78b56cdde4e44ull
//   0x7bdeb8440d39fc09ull -> 0x9a785fe3177b109eull
//   0xdd848e47d749b219ull -> 0x2b756cb31127c248ull
//   0x8de881e198fe88d4ull -> 0x95c5e75e4b75a1a5ull
//   0xbb1001fea5e75ed6ull -> 0x2d148515e67e7555ull
//   0xdd848e47d749b219ull -> 0x2b756cb31127c248ull
//   0xbb1001fea5e75ed6ull -> 0x2d148515e67e7555ull
//   0x3e5c1a4a0552674aull -> 0x540aa8fd7e0174ffull
//   0xcf22f37ee32bf973ull -> 0x38f5bba6f348694bull
//   0x3a2751fcd011a976ull -> 0xa161562c80f71c61ull
//   0x3e5c1a4a0552674aull -> 0x540aa8fd7e0174ffull
//   0x3a2751fcd011a976ull -> 0xa161562c80f71c61ull
//   0x3a2e56346db570edull -> 0xfc72de8494f274d3ull
//   0xb5133237ce7dca72ull -> 0xa23ee91379ff1010ull
//   0x3f06779a4feeffbfull -> 0xd574377f6a2e81fcull
//   0x3a2e56346db570edull -> 0xfc72de8494f274d3ull
//   0x3f06779a4feeffbfull -> 0xd574377f6a2e81fcull
//   0x9a041fa5d23bf6ebull -> 0x776ca1e36a17066cull
//   0x66d2bbdecb33e073ull -> 0x5f6bdbf35f65a375ull
//   0x6cfa19ce21d79028ull -> 0x843a8661267e9ac3ull
//   0x9a041fa5d23bf6ebull -> 0x776ca1e36a17066cull
//   0x6cfa19ce21d79028ull -> 0x843a8661267e9ac3ull
//   0x70d478e630587247ull -> 0xee5d84e5a1a8fdaeull
//   0x51841cba053fd325ull -> 0x89c35840ddec4944ull
//   0x91acb788312d6300ull -> 0xbe671665fdcdf3f1ull
//   0x70d478e630587247ull -> 0xee5d84e5a1a8fdaeull
//   0x91acb788312d6300ull -> 0xbe671665fdcdf3f1ull
//   0xe5780452b4674218ull -> 0x7aa4fa48f769cdf4ull
//   0x10b76551d02caedcull -> 0x9605de798d551632ull
//   0x8ebf53e7a244d115ull -> 0x6d819e05c859a8ccull
//   0xe5780452b4674218ull -> 0x7aa4fa48f769cdf4ull
//   0x8ebf53e7a244d115ull -> 0x6d819e05c859a8ccull
//   0xd416ae27a791522bull -> 0xbf6b48bbd4df6b59ull
//   0x9ec398bc91e76f10ull -> 0xa6c19f59fff6b488ull
//   0x946a0f7f69d745b0ull -> 0x8fc9fb5f8f5d0a7bull
//   0xd416ae27a791522bull -> 0xbf6b48bbd4df6b59ull
//   0x946a0f7f69d745b0ull -> 0x8fc9fb5f8f5d0a7bull
//   0xc43ce97cb72a2d9full -> 0x223c828793879080ull
//   0x6a4a3f5cdf60de75ull -> 0x84ac0d24fbc648baull
//   0xc3d3c03a41b77f21ull -> 0x9dd068204cfbf1deull
//   0xc43ce97cb72a2d9full -> 0x223c828793879080ull
//   0xc3d3c03a41b77f21ull -> 0x9dd068204cfbf1deull
//   0xfccc10c57d1a55a1ull -> 0x62168c64dbd2995full
//   0x3279636e457f0fa3ull -> 0x7f107a66115d512eull
//   0x11318e8304af0a31ull -> 0x36518f283682e222ull
//   0xfccc10c57d1a55a1ull -> 0x62168c64dbd2995full
//   0x11318e8304af0a31ull -> 0x36518f283682e222ull
//   0x41d1cd1e864edda1ull -> 0x9877b1ed0dee06abull
//   0xde622faf400acedbull -> 0xf1df82a60af5fcb2ull
//   0xda1a64ffd95d3e68ull -> 0x035104f87196f203ull
//   0x41d1cd1e864edda1ull -> 0x9877b1ed0dee06abull
//   0xda1a64ffd95d3e68ull -> 0x035104f87196f203ull
//   0x720824b391d117cbull -> 0xdfc95bae62636d8bull
//   0x918ca1ad28285c3eull -> 0x5695cd50949ae620ull
//   0x03c08393c532caa7ull -> 0xcd83e725a3b759d6ull
//   0x720824b391d117cbull -> 0xdfc95bae62636d8bull
//   0x03c08393c532caa7ull -> 0xcd83e725a3b759d6ull
//   0x9d37d1cb690d0c02ull -> 0x27886d62cd3c552eull
//   0x43e5f1e789266c92ull -> 0xe157dedf6ed2d28dull
//   0xdc3128069d7af835ull -> 0xd093245c76664582ull
//   0x9d37d1cb690d0c02ull -> 0x27886d62cd3c552eull
//   0xdc3128069d7af835ull -> 0xd093245c76664582ull
//   0x0dbf4f41ac5f5dcaull -> 0x6770a0e4a88d85f4ull
//   0xedffae4394893363ull -> 0x51bcd134d5892394ull
//   0x850b243b1ed31751ull -> 0x543cf6934870db74ull
//   0x0dbf4f41ac5f5dcaull -> 0x6770a0e4a88d85f4ull
//   0x850b243b1ed31751ull -> 0x543cf6934870db74ull
//   0x6e5c2dfcd6ccc276ull -> 0xf2cf8cf3390afeb2ull
//   0x040058505231f4abull -> 0x131bd150d11a065aull
//   0xc25779b77fc30260ull -> 0x583fd8d6ab9f4cefull
//   0x6e5c2dfcd6ccc276ull -> 0xf2cf8cf3390afeb2ull
//   0xc25779b77fc30260ull -> 0x583fd8d6ab9f4cefull
//   0x895ad68d49f201d7ull -> 0xce77d5363f341752ull
//   0xa50d5cc113b936ceull -> 0xca1113597c7c9ee1ull
//   0xf7d3348b622df480ull -> 0x4781168fc019aae3ull
//   0x895ad68d49f201d7ull -> 0xce77d5363f341752ull
//   0xf7d3348b622df480ull -> 0x4781168fc019aae3ull
//   0x8a6ba173e040dcf0ull -> 0x49f6390d91dc2c5bull
//   0x4fffcb4faec6e0ecull -> 0x3f998b46000f0321ull
//   0x4aea474d3e0c2336ull -> 0x2deeb142c2c20871ull
//   0x8a6ba173e040dcf0ull -> 0x49f6390d91dc2c5bull
//   0x4aea474d3e0c2336ull -> 0x2deeb142c2c20871ull
//   0x5acb905076a3c138ull -> 0x151cfd545ea0c3f0ull
//   0x273ecab0b39ae7cdull -> 0xd77ef926f1ae6d0aull
//   0xe6ca192cf88b2711ull -> 0x54587815c39120e9ull
//   0x5acb905076a3c138ull -> 0x151cfd545ea0c3f0ull
//   0xe6ca192cf88b2711ull -> 0x54587815c39120e9ull
//   0xf0df0de89db7d2c3ull -> 0x60dc87b8484f1c51ull
//   0xe0a23257b8148521ull -> 0x883bc7e93169fd8dull
//   0xad6d6d2577cca5c9ull -> 0x7fba9d3a3fc175c8ull
//   0x0df8e8c089d28d8dull -> 0x1f6e762875c4fe15ull
//   0xf0df0de89db7d2c3ull -> 0x60dc87b8484f1c51ull
//   0xad6d6d2577cca5c9ull -> 0x7fba9d3a3fc175c8ull
//   0x0df8e8c089d28d8dull -> 0x1f6e762875c4fe15ull
//   0xb433974ea7532116ull -> 0x0dd55b9197acf776ull
//   0x62d4f02e0c876a12ull -> 0x5e95e8e0649802daull
//   0xc3a4d10763d7cd21ull -> 0x2567ce79fb570f6eull
//   0xb433974ea7532116ull -> 0x0dd55b9197acf776ull
//   0xc3a4d10763d7cd21ull -> 0x2567ce79fb570f6eull
//   0x1e850c93e10db720ull -> 0x3174ce978033d862ull
//   0xd12080d9c7358d18ull -> 0xf06941dcd38ef37full
//   0x25b955291c6149fbull -> 0x9881cef6f7bf8664ull
//   0x1e850c93e10db720ull -> 0x3174ce978033d862ull
//   0x25b955291c6149fbull -> 0x9881cef6f7bf8664ull
//   0x723c8fd8614f55f8ull -> 0x98fbd618b46ff892ull
//   0xded5590c60c28047ull -> 0x19d034c09b605b7eull
//   0xade4ec1a640600d9ull -> 0x333e1ac5a63de6daull
//   0x723c8fd8614f55f8ull -> 0x98fbd618b46ff892ull
//   0xade4ec1a640600d9ull -> 0x333e1ac5a63de6daull
//   0x7a88bb2714caecb7ull -> 0xb186c9ceca83c92bull
//   0xdbbb80e79328eae1ull -> 0xf0029b329b0c3073ull
//   0x3868f29494795274ull -> 0x0be4da686faa90fbull
//   0x7a88bb2714caecb7ull -> 0xb186c9ceca83c92bull
//   0x3868f29494795274ull -> 0x0be4da686faa90fbull
//   0xfe34acea1adf1a62ull -> 0x4339f5683e5d9d50ull
//   0x73fd474c273da61full -> 0x1e6b8d95f5260b21ull
//   0xe1ea4c4dc7a8c5d3ull -> 0xdc3454acbf2bf018ull
//   0xfe34acea1adf1a62ull -> 0x4339f5683e5d9d50ull
//   0xe1ea4c4dc7a8c5d3ull -> 0xdc3454acbf2bf018ull
//   0xbe7e55af918d9875ull -> 0x029837a97e91a404ull
//   0x4bd1bde4f17aef71ull -> 0x81224a102d710744ull
//   0xa881684bfda0e4eeull -> 0xc55196668a24675dull
//   0xbe7e55af918d9875ull -> 0x029837a97e91a404ull
//   0xa881684bfda0e4eeull -> 0xc55196668a24675dull
//   0x31277135f37314d7ull -> 0x1bb3b2eb9acd156full
//   0xd15171d28e7b56eeull -> 0xb3848ee29453ab0cull
//   0x6b18be4c9af9357aull -> 0x4c8c358abb709b75ull
//   0x31277135f37314d7ull -> 0x1bb3b2eb9acd156full
//   0x6b18be4c9af9357aull -> 0x4c8c358abb709b75ull
//   0x3766902dcd27bb8dull -> 0x9107c4b6e7f5d3f7ull
//   0x86c037f268482c1cull -> 0x62641ec31b253e4full
//   0xb1492510696a00f1ull -> 0x32b836f21c8326caull
//   0x3766902dcd27bb8dull -> 0x9107c4b6e7f5d3f7ull
//   0xb1492510696a00f1ull -> 0x32b836f21c8326caull
//   0x354bd1255d775fc2ull -> 0xf04d6523ce72478full
//   0x4c8d9a58259bc563ull -> 0xb3b858ba4228bb64ull
//   0xe06fa9d7cd632037ull -> 0x72662287753f38b0ull
//   0x354bd1255d775fc2ull -> 0xf04d6523ce72478full
//   0xe06fa9d7cd632037ull -> 0x72662287753f38b0ull
//   0x1884409acb76a8edull -> 0xae9d92e476d4faaeull
//   0xf44a1f4bf6da8b54ull -> 0x34cedff60ba045cdull
//   0x6576b6a3d5b5481cull -> 0xb62c4ab711f310abull
//   0x1884409acb76a8edull -> 0xae9d92e476d4faaeull
//   0x6576b6a3d5b5481cull -> 0xb62c4ab711f310abull
//   0x1b7a7353647de00full -> 0x4659f2d7c03ae90cull
//   0xdedb5d1d93416ce8ull -> 0xb337f4bdec5367a8ull
//   0xf3e62779123d7565ull -> 0xae7b35c71e310fbaull
//   0xd588e589a30dccceull -> 0xc16cd5bf76e59d0bull
//   49 -> 50
//   1 -> 2
//   0x1b7a7353647de00full -> 0x4659f2d7c03ae90cull
//   0xf3e62779123d7565ull -> 0xae7b35c71e310fbaull
//   0xd588e589a30dccceull -> 0xc16cd5bf76e59d0bull
//   49 -> 50
//   1 -> 2
//   0x26de460e1c2fe6afull -> 0x5a0349e9d9cd4fefull
//   0x030b91dfbafc5cefull -> 0x8cbd3c9bc0aa3c4eull
//   0xea08519db336536aull -> 0xe939d99b5d132647ull
//   0x26de460e1c2fe6afull -> 0x5a0349e9d9cd4fefull
//   0xea08519db336536aull -> 0xe939d99b5d132647ull
//   0x53e797f5a68e5befull -> 0x68d3cc35a9ee39e8ull
//   0xf64493f8efe729b2ull -> 0x1020f6b191525504ull
//   0xce921b506ee32752ull -> 0xd0617cad14a26fe3ull
//   0x53e797f5a68e5befull -> 0x68d3cc35a9ee39e8ull
//   0xce921b506ee32752ull -> 0xd0617cad14a26fe3ull
//   0x7735dc1f8cfd47ffull -> 0x1bf01f390698163aull
//   0xfca78ac2a4fd19ceull -> 0x4103ef6d62a39e79ull
//   0x71851cadb1c2e148ull -> 0x7d417f64d4e3f969ull
//   0x7735dc1f8cfd47ffull -> 0x1bf01f390698163aull
//   0x71851cadb1c2e148ull -> 0x7d417f64d4e3f969ull
//   0x20fcacbd1447428aull -> 0x1531d1e6fc86a75dull
//   0xa08109f295f4ac63ull -> 0xb8da23882b1112d2ull
//   0x2fb4637b0be4c0ddull -> 0x049479a355bb0542ull
//   0x20fcacbd1447428aull -> 0x1531d1e6fc86a75dull
//   0x2fb4637b0be4c0ddull -> 0x049479a355bb0542ull
//   0x8e4ca628ae012375ull -> 0x3d406dbdcf803bc5ull
//   0xde8089eb9bb8741bull -> 0x15a8ef4058f74d87ull
//   0xafc7e4ba2802de98ull -> 0x5ebdfb83ae4ab66full
//   0x8e4ca628ae012375ull -> 0x3d406dbdcf803bc5ull
//   0xafc7e4ba2802de98ull -> 0x5ebdfb83ae4ab66full
//   0x62c40d4d454dc4d3ull -> 0xafbb84918d563f29ull
//   0xb4628ea564845927ull -> 0x8a74f12a4b834105ull
//   0xc76c4791ecddc6f2ull -> 0x2f6525dffdc2c7edull
//   0x62c40d4d454dc4d3ull -> 0xafbb84918d563f29ull
//   0xc76c4791ecddc6f2ull -> 0x2f6525dffdc2c7edull
//   0x7b6a1fc1cdfd15ddull -> 0x30d5743d77b224f9ull
//   0xffd184c6ff953a3full -> 0x698bb77401a8b5a5ull
//   0x36df3f139216fc4eull -> 0xc4f9467e830ba0adull
//   0x7b6a1fc1cdfd15ddull -> 0x30d5743d77b224f9ull
//   0x36df3f139216fc4eull -> 0xc4f9467e830ba0adull
//   0x81371a3b27a05013ull -> 0x49396da6acd1802cull
//   0xccebb2451bc944c2ull -> 0x6a67a26f00a612c1ull
//   0x90f606000370fe62ull -> 0x9c406391ac26ce52ull
//   0x1e7fc81ff0450a18ull -> 0x43de52ef572c4796ull
//   19 -> 18
//   0x81371a3b27a05013ull -> 0x49396da6acd1802cull
//   0x90f606000370fe62ull -> 0x9c406391ac26ce52ull
//   0x1e7fc81ff0450a18ull -> 0x43de52ef572c4796ull
//   19 -> 18
//   0xbba7fcc9a325c146ull -> 0x0d1970751bbe3b2cull
//   0x37a65fd2d57aa320ull -> 0xf5bb7b7598eda9f2ull
//   0x67d60b5689dff049ull -> 0x11de8034b64362ccull
//   0x289f57abfc80d534ull -> 0x96d287c262b36563ull
//   19 -> 18
//   0xbba7fcc9a325c146ull -> 0x0d1970751bbe3b2cull
//   0x67d60b5689dff049ull -> 0x11de8034b64362ccull
//   0x289f57abfc80d534ull -> 0x96d287c262b36563ull
//   19 -> 18
//   0x93660866a80a91bfull -> 0xe736dde0376cfe4cull
//   0x70ad467178038a6eull -> 0xf007cba5b633a14cull
//   0x60f49ba423d5152eull -> 0xdabef2a1963a98b5ull
//   0x93660866a80a91bfull -> 0xe736dde0376cfe4cull
//   0x60f49ba423d5152eull -> 0xdabef2a1963a98b5ull
//   0x9365354e49691b5eull -> 0x2b66bab08cd345eaull
//   0x9cc46e7f5bff516bull -> 0xac49233e7754a5d4ull
//   0xdd7389fa5b5c16b5ull -> 0x954b9caa1f04de32ull
//   0x9365354e49691b5eull -> 0x2b66bab08cd345eaull
//   0xdd7389fa5b5c16b5ull -> 0x954b9caa1f04de32ull
//   0x5e0dae6309c58233ull -> 0xbf3a3bcf3d9ef8fbull
//   0x509d46b5b98610e7ull -> 0x47c9a620ddbb2fc7ull
//   0x9893d99979a5a793ull -> 0xb3a45dc9e08d8d5bull
//   0x5e0dae6309c58233ull -> 0xbf3a3bcf3d9ef8fbull
//   0x9893d99979a5a793ull -> 0xb3a45dc9e08d8d5bull
//   0x917768560414da1full -> 0x10933b15f8e0e337ull
//   0xf602c0a19893cc12ull -> 0xea82bc51eae972b8ull
//   0x388cc7e467bed3b5ull -> 0x4325a38f19991660ull
//   0x917768560414da1full -> 0x10933b15f8e0e337ull
//   0x388cc7e467bed3b5ull -> 0x4325a38f19991660ull
//   0xc69ccfdc2a56879cull -> 0x0eb6693397424bbdull
//   0x7f21b0ab21699b46ull -> 0xcda6a8584cc739d0ull
//   0x0801ef11f905fa55ull -> 0x99b7141dc1c1ea4eull
//   0xc69ccfdc2a56879cull -> 0x0eb6693397424bbdull
//   0x0801ef11f905fa55ull -> 0x99b7141dc1c1ea4eull
//   0x3913803422f616f7ull -> 0xb301d8e9e5eaff26ull
//   0x558ae513633974eeull -> 0x3857a1acf9185922ull
//   0xc76569a829c9bac8ull -> 0x565882673a69cb5full
//   0x3913803422f616f7ull -> 0xb301d8e9e5eaff26ull
//   0xc76569a829c9bac8ull -> 0x565882673a69cb5full
//   0xfd252c2d9fd495d5ull -> 0xd67265152921bf8eull
//   0xa931b076f5c9dbcfull -> 0x46563172248a457eull
//   0xcd740a40eeabe2a8ull -> 0x9ddcd5324610df9full
//   0xfd252c2d9fd495d5ull -> 0xd67265152921bf8eull
//   0xcd740a40eeabe2a8ull -> 0x9ddcd5324610df9full
//   0x675e97b37941691bull -> 0xa50fcee99f0d9538ull
//   0xa6ab952077ebdb70ull -> 0x637c4016e978c365ull
//   0x3df4a8457b14cf0aull -> 0x70ebb721eda8ba25ull
//   0x675e97b37941691bull -> 0xa50fcee99f0d9538ull
//   0x3df4a8457b14cf0aull -> 0x70ebb721eda8ba25ull
//   0xab6d64a6753f7a86ull -> 0xf4e25409c5717eaeull
//   0xb2c57eadbbef71e2ull -> 0x4df0c30eb09cf8feull
//   0xc9742a5aa566b37bull -> 0x47e53c3ec0f4f858ull
//   0xab6d64a6753f7a86ull -> 0xf4e25409c5717eaeull
//   0xc9742a5aa566b37bull -> 0x47e53c3ec0f4f858ull
//   0xe0dbd4b0f2f308c3ull -> 0xc41884b195a49ef0ull
//   0x3f6e14c48cfd2a6eull -> 0x7c1957a99a606569ull
//   0x1f8009882e2e132dull -> 0xcac75ec1a6973f96ull
//   0xe0dbd4b0f2f308c3ull -> 0xc41884b195a49ef0ull
//   0x1f8009882e2e132dull -> 0xcac75ec1a6973f96ull
//   0x37f2ce1cf0a4cb26ull -> 0xe8d45ecf4dd1e4bdull
//   0x3cf05a1a18aa6571ull -> 0x85c89b5878af1490ull
//   0xb09f5cbd6e3ad9d3ull -> 0xa75f707fbc3b1aa4ull
//   0x37f2ce1cf0a4cb26ull -> 0xe8d45ecf4dd1e4bdull
//   0xb09f5cbd6e3ad9d3ull -> 0xa75f707fbc3b1aa4ull
//   0x37c603fc7edb2f5eull -> 0x78cc5037d975742eull
//   0xb6a10f2cdd48aed5ull -> 0x72f62f87e37b2995ull
//   0xbf8260719a746678ull -> 0xf11790b25f764313ull
//   0x37c603fc7edb2f5eull -> 0x78cc5037d975742eull
//   0xbf8260719a746678ull -> 0xf11790b25f764313ull
//   0x1956b44a00fd53c3ull -> 0x552c767309cc872bull
//   0xcec6aabbfb9ae058ull -> 0x54d9ca78b14aff58ull
//   0xa55dba5b2b5abae7ull -> 0x32dafc716a8b5b6cull
//   0x1956b44a00fd53c3ull -> 0x552c767309cc872bull
//   0xa55dba5b2b5abae7ull -> 0x32dafc716a8b5b6cull
//   0x9f309b75fcce78c8ull -> 0x2dfbeea2a395c0abull
//   0xdf075de8fdc7865bull -> 0xb929196f979db6a9ull
//   0x68cd3c35bf410322ull -> 0xde11e31f3abe73f5ull
//   0x9f309b75fcce78c8ull -> 0x2dfbeea2a395c0abull
//   0x68cd3c35bf410322ull -> 0xde11e31f3abe73f5ull
//   0x67d182f65ad9e1eaull -> 0x97399ba2006b6d46ull
//   0xbba8c1a2ee0c4deaull -> 0x806c805a13fca03aull
//   0x6f01715c79850e70ull -> 0x5ad8c3d4f4a1cfb9ull
//   0x67d182f65ad9e1eaull -> 0x97399ba2006b6d46ull
//   0x6f01715c79850e70ull -> 0x5ad8c3d4f4a1cfb9ull
//   0x9268a900bb3da913ull -> 0x3150e2176d9b6880ull
//   0xfbb521edd0212d81ull -> 0x9c56439fa343d392ull
//   0x9fab9f07e04c68f1ull -> 0xafdb94d77998cf6cull
//   0x9268a900bb3da913ull -> 0x3150e2176d9b6880ull
//   0x9fab9f07e04c68f1ull -> 0xafdb94d77998cf6cull
//   0x0bc27ead9572e306ull -> 0xeebb3db41b55e08aull
//   0x4f6206503bed5a6aull -> 0x62da39c3c7e208e5ull
//   0x0a017783265ebd7aull -> 0x4d496430514dd222ull
//   0x0bc27ead9572e306ull -> 0xeebb3db41b55e08aull
//   0x0a017783265ebd7aull -> 0x4d496430514dd222ull
//   0x3c2983ab8b517dd8ull -> 0x4595167f5eb63439ull
//   0xcf0f1215380df249ull -> 0xdd2cc7efd7f362c6ull
//   0xd2fe10a67ce9c9ffull -> 0x093d56bf5927634eull
//   0x3c2983ab8b517dd8ull -> 0x4595167f5eb63439ull
//   0xd2fe10a67ce9c9ffull -> 0x093d56bf5927634eull
//   0x704c2c9dbe0f5663ull -> 0x3a98719391c0b9a5ull
//   0xb8357a09379c08c0ull -> 0x2711c4bbdd928d45ull
//   0x7cd9c219980cb10bull -> 0xb603a7749537ae04ull
//   0x704c2c9dbe0f5663ull -> 0x3a98719391c0b9a5ull
//   0x7cd9c219980cb10bull -> 0xb603a7749537ae04ull
//   0x6f25690ba93655ceull -> 0xaf1416028e5e23ccull
//   0x6e5adb8695f1dc2full -> 0xcf3772a0119a7c7aull
//   0xd0ceefbbeb83b0a3ull -> 0xea7bf3a7f443450cull
//   0x6f25690ba93655ceull -> 0xaf1416028e5e23ccull
//   0xd0ceefbbeb83b0a3ull -> 0xea7bf3a7f443450cull
//   0xfc687836b35c8068ull -> 0xf708adb1a8070f38ull
//   0x0ded3c8420d4149bull -> 0x78466c93ba7dba4bull
//   0xbe01756b9b9e4a97ull -> 0x27b99db449cdc13cull
//   0xfc687836b35c8068ull -> 0xf708adb1a8070f38ull
//   0xbe01756b9b9e4a97ull -> 0x27b99db449cdc13cull
//   0x98c6dee0337c0246ull -> 0xf385cb678d619d4aull
//   0x6ae313ca4dcd6a8full -> 0x0790b09d34424626ull
//   0x9f9d9cf321145a2eull -> 0x6d6f3c2006b9b3e1ull
//   0x98c6dee0337c0246ull -> 0xf385cb678d619d4aull
//   0x9f9d9cf321145a2eull -> 0x6d6f3c2006b9b3e1ull
//   0x1d879028c6adc4f3ull -> 0xce815905f91db6fcull
//   0xb1d224fdc940d5f5ull -> 0x0108702295578ca8ull
//   0x0e5356d94869b440ull -> 0x41db5911cf2cb6bfull
//   0x1d879028c6adc4f3ull -> 0xce815905f91db6fcull
//   0x0e5356d94869b440ull -> 0x41db5911cf2cb6bfull
//   0x8061cfcbd5cc0e35ull -> 0xe8ed13bbc24926a0ull
//   0xd94953e31987d158ull -> 0xbfdd7176790b5de5ull
//   0x30e0e67014ac4f42ull -> 0xc5fa1656a6044fadull
//   0x8061cfcbd5cc0e35ull -> 0xe8ed13bbc24926a0ull
//   0x30e0e67014ac4f42ull -> 0xc5fa1656a6044fadull
//   0x25012f221139d5e2ull -> 0xb64fcb03f3643704ull
//   0xc5c63d4a9e1658a9ull -> 0x2300b6eb6197b945ull
//   0x81535eb933e496e7ull -> 0x0055f1963249e696ull
//   0x06447af5e36929a2ull -> 0xd6943cf3d9863e54ull
//   0x25012f221139d5e2ull -> 0xb64fcb03f3643704ull
//   0x81535eb933e496e7ull -> 0x0055f1963249e696ull
//   0x06447af5e36929a2ull -> 0xd6943cf3d9863e54ull
//   0xfa9280370b7321feull -> 0xb802dd92b7877dcbull
//   0xbcc81e52f947129dull -> 0xf12ef66e9cc97eceull
//   0xe1625854f4ff61ccull -> 0x6ae577a186816da5ull
//   0xfa9280370b7321feull -> 0xb802dd92b7877dcbull
//   0xe1625854f4ff61ccull -> 0x6ae577a186816da5ull
//   0xef3922b2dfcc8e6cull -> 0x24b13dc65c595eb5ull
//   0xbb21b040f29df241ull -> 0xe4986216a64c2c1eull
//   0xd38a7850a4aa9e61ull -> 0x5d77441196475b56ull
//   0xef3922b2dfcc8e6cull -> 0x24b13dc65c595eb5ull
//   0xd38a7850a4aa9e61ull -> 0x5d77441196475b56ull
//   0x79641d2fb28dba94ull -> 0x637cbecce0a9b931ull
//   0x8d04321ce64b24baull -> 0x5a8ff529636ce203ull
//   0x2716f24d9de83178ull -> 0x72bccf1954774cefull
//   0x79641d2fb28dba94ull -> 0x637cbecce0a9b931ull
//   0x2716f24d9de83178ull -> 0x72bccf1954774cefull
//   0x7be699b6f2f3f17aull -> 0x3e59560ff4f698fdull
//   0xdd77c88f59bb0ba4ull -> 0x75acd30d1148efc7ull
//   0xbcf1aa1226cdb750ull -> 0x5051e9e3f7a1d8fbull
//   0x7be699b6f2f3f17aull -> 0x3e59560ff4f698fdull
//   0xbcf1aa1226cdb750ull -> 0x5051e9e3f7a1d8fbull
//   0x51d8af37dd3648b1ull -> 0x7aa2d221c9cb3a6eull
//   0xb68e014c1a4c2548ull -> 0xf9b5315214f140acull
//   0x3d2538c859eb35ddull -> 0x7526be438124848eull
//   0x51d8af37dd3648b1ull -> 0x7aa2d221c9cb3a6eull
//   0x3d2538c859eb35ddull -> 0x7526be438124848eull
//   0x1974abdee8187b97ull -> 0xfb5933f688f44bf4ull
//   0x0b775cd4cd5dc177ull -> 0xd433212d364c89ffull
//   0xd8069e61ccd6cf22ull -> 0xaa2fe85cc2fa9210ull
//   0x439c57cd4508315bull -> 0xddfd0a5dbe87c1dcull
//   68 -> 65
//   15 -> 14
//   0x1974abdee8187b97ull -> 0xfb5933f688f44bf4ull
//   0xd8069e61ccd6cf22ull -> 0xaa2fe85cc2fa9210ull
//   0x439c57cd4508315bull -> 0xddfd0a5dbe87c1dcull
//   68 -> 65
//   15 -> 14
//   0xc9cad01fb464932aull -> 0x058301f68d8551b3ull
//   0x5756b6d330a579d2ull -> 0xf5b0b28ae2a6a4d1ull
//   0x6905921f420a2e09ull -> 0xf663d8652985f92aull
//   0xc82361add95ad32cull -> 0x911e63caa34baf97ull
//   68 -> 65
//   15 -> 14
//   0xc9cad01fb464932aull -> 0x058301f68d8551b3ull
//   0x6905921f420a2e09ull -> 0xf663d8652985f92aull
//   0xc82361add95ad32cull -> 0x911e63caa34baf97ull
//   68 -> 65
//   15 -> 14
//   0xb5b974cc2848061full -> 0x45cba3e3bf03c808ull
//   0xdfe93e5a247b2eb3ull -> 0x4a9d10cd839674eaull
//   0x241d8b6ac00be7ecull -> 0xf4e353a003b36e97ull
//   0xb5b974cc2848061full -> 0x45cba3e3bf03c808ull
//   0x241d8b6ac00be7ecull -> 0xf4e353a003b36e97ull
//   0xbe0ac1195cf36dd2ull -> 0xf2ca8fec377444dcull
//   0x0e916a89ff0a64d0ull -> 0xf479176234dffbc6ull
//   0x7f3d71116156dc8cull -> 0x9cddb79121155c8bull
//   0xbe0ac1195cf36dd2ull -> 0xf2ca8fec377444dcull
//   0x7f3d71116156dc8cull -> 0x9cddb79121155c8bull
//   0x00d87cd01624717dull -> 0x029f1b140d6ca5ffull
//   0xf996929b13ad8461ull -> 0x2565d88326348821ull
//   0xe06c2b6f0980029cull -> 0x12b811980c62a07bull
//   0x00d87cd01624717dull -> 0x029f1b140d6ca5ffull
//   0xe06c2b6f0980029cull -> 0x12b811980c62a07bull
//   0xb0f12810846e3b1cull -> 0x3d53d3b18b9ca319ull
//   0xb5e86c88d3a7a1dcull -> 0x5f2a401e4051c7f5ull
//   0x4be0d1a564a3689full -> 0xf394a8ec644243e0ull
//   0xb0f12810846e3b1cull -> 0x3d53d3b18b9ca319ull
//   0x4be0d1a564a3689full -> 0xf394a8ec644243e0ull
//   0x437db51f954d37f4ull -> 0x6fd5800d4b3f1c3dull
//   0xd61f750bed22a8f5ull -> 0xe1c16c3c1c88693bull
//   0x12e2c0f4c1fcfa5eull -> 0x0967b13fa0807d5dull
//   0x437db51f954d37f4ull -> 0x6fd5800d4b3f1c3dull
//   0x12e2c0f4c1fcfa5eull -> 0x0967b13fa0807d5dull
//   0x6ae2445ee9130cd6ull -> 0x0e66dc3de6347e28ull
//   0x5f52bdb4bdf24ee7ull -> 0x16cea36242d0f3f9ull
//   0xf5bade10785f41c3ull -> 0xc391796ba23d0610ull
//   0x6ae2445ee9130cd6ull -> 0x0e66dc3de6347e28ull
//   0xf5bade10785f41c3ull -> 0xc391796ba23d0610ull
//   0xae0da68b738ee606ull -> 0xbf8bb98afb1fec6cull
//   0x6bea32bc754979a8ull -> 0x9ff5f4dc4740b43cull
//   0x8fd52c9af259d74full -> 0x3f9179aeed8d2a11ull
//   0xae0da68b738ee606ull -> 0xbf8bb98afb1fec6cull
//   0x8fd52c9af259d74full -> 0x3f9179aeed8d2a11ull
//   0x940141a87e6d948bull -> 0x39190ecebd1a2f58ull
//   0xcdd64d9da38c0e80ull -> 0xaf9caffb50f17bb0ull
//   0x367cb723e9f0ffb3ull -> 0xaddafaa4f8e0373dull
//   0x940141a87e6d948bull -> 0x39190ecebd1a2f58ull
//   0x367cb723e9f0ffb3ull -> 0xaddafaa4f8e0373dull
//   0x3e5c0a6deef92a1cull -> 0x7ca4f8a67b8c71a1ull
//   0xf2282dd69a37e830ull -> 0xed985db90ea4de8full
//   0xc755801e105be215ull -> 0x49dee91019dc7ff1ull
//   0x837496cb44792878ull -> 0xb1063ac3c4a06069ull
//   15 -> 14
//   0x3e5c0a6deef92a1cull -> 0x7ca4f8a67b8c71a1ull
//   0xc755801e105be215ull -> 0x49dee91019dc7ff1ull
//   0x837496cb44792878ull -> 0xb1063ac3c4a06069ull
//   15 -> 14
//   0xed73f332c3746bb5ull -> 0xe5d0499d8a35c4f7ull
//   0xb5cb38139679e0e9ull -> 0xe024f76c7ad52c07ull
//   0xb0b6d5d740cf1449ull -> 0xe5494a46eb060555ull
//   0xf68b8ba9b6469778ull -> 0x82363a731d6027fdull
//   15 -> 14
//   0xed73f332c3746bb5ull -> 0xe5d0499d8a35c4f7ull
//   0xb0b6d5d740cf1449ull -> 0xe5494a46eb060555ull
//   0xf68b8ba9b6469778ull -> 0x82363a731d6027fdull
//   15 -> 14
//   0xaf42b283b7bdc332ull -> 0xd27ab0398d03aa1dull
//   0x14aef99cef03c3ffull -> 0xc9ae5b12a8c24844ull
//   0x8400600e16856c1eull -> 0x52cf755d922b2da1ull
//   0xaf42b283b7bdc332ull -> 0xd27ab0398d03aa1dull
//   0x8400600e16856c1eull -> 0x52cf755d922b2da1ull
//   0x88dce53fe9fa0c41ull -> 0x0d73732ff2d5463eull
//   0x0c5d29c3b42e315eull -> 0x8454c74b8a3bb296ull
//   0x377c609fc4da4007ull -> 0x37b2bdaf0b4b1eb4ull
//   0x88dce53fe9fa0c41ull -> 0x0d73732ff2d5463eull
//   0x377c609fc4da4007ull -> 0x37b2bdaf0b4b1eb4ull
//   0x1233692d58bd5318ull -> 0x85247234520f36adull
//   0x4ec30f135772a457ull -> 0xc1bf09519bdee3e2ull
//   0x542c23e8443eaaa3ull -> 0x92115bfbb46d38c0ull
//   0x1233692d58bd5318ull -> 0x85247234520f36adull
//   0x542c23e8443eaaa3ull -> 0x92115bfbb46d38c0ull
//   0x46a72187f31b68f6ull -> 0x3e72bce3373b9514ull
//   0x325f8d542908c524ull -> 0xed7846b53337ded0ull
//   0xfab331f3f258c00bull -> 0x47396095f1fa7774ull
//   0x46a72187f31b68f6ull -> 0x3e72bce3373b9514ull
//   0xfab331f3f258c00bull -> 0x47396095f1fa7774ull
//   0x80e147a313216a73ull -> 0x99ba735edf8b97dfull
//   0x14cf84cece9dc0c8ull -> 0x6aa8fe4d6821b2e0ull
//   0xdd745934d9df1d02ull -> 0xaca855717a655f0dull
//   0x80e147a313216a73ull -> 0x99ba735edf8b97dfull
//   0xdd745934d9df1d02ull -> 0xaca855717a655f0dull
//   0xc312df17771e754full -> 0x5ceee4e0215e4d6aull
//   0x534db155f1164278ull -> 0xf9153f1ae9811323ull
//   0xd79fde8123ee237full -> 0x82eefe3d5e008f8cull
//   0xc312df17771e754full -> 0x5ceee4e0215e4d6aull
//   0xd79fde8123ee237full -> 0x82eefe3d5e008f8cull
//   0xdb18a3216f0fed28ull -> 0x7d93b43723748932ull
//   0x2fe4677a07d50f9full -> 0xad957acfbe94c324ull
//   0xc91b0d5649b74023ull -> 0x7b30dbae40bb325eull
//   0xdb18a3216f0fed28ull -> 0x7d93b43723748932ull
//   0xc91b0d5649b74023ull -> 0x7b30dbae40bb325eull
//   0x2bc0a6a2a2c9ba2aull -> 0x98c1814a963215a6ull
//   0x6d2c649e9cdcd234ull -> 0x349484b1da4c24b4ull
//   0x966d6c84c7d1d1faull -> 0x61e5c6018532e914ull
//   0x2bc0a6a2a2c9ba2aull -> 0x98c1814a963215a6ull
//   0x966d6c84c7d1d1faull -> 0x61e5c6018532e914ull
//   0x46dcbf870f0188a6ull -> 0x3ec5d4576ae37e63ull
//   0xaea6d134627770e5ull -> 0x5f972065b0dd6cf6ull
//   0x3952af9cfc21e320ull -> 0xc7b9c9a4aa5af90full
//   0x46dcbf870f0188a6ull -> 0x3ec5d4576ae37e63ull
//   0x3952af9cfc21e320ull -> 0xc7b9c9a4aa5af90full
//   0xe3a3f66602e1488aull -> 0x139d5421f09b6a19ull
//   0x257dccd41929d526ull -> 0xe179c247c630654eull
//   0x2cdf147863462f38ull -> 0x3740219bd46ebe3bull
//   0xe3a3f66602e1488aull -> 0x139d5421f09b6a19ull
//   0x2cdf147863462f38ull -> 0x3740219bd46ebe3bull
//   0x6d23c061b62b0587ull -> 0xfa3f596e54a6a2d9ull
//   0x1313d5ec660ee864ull -> 0xc10e95906e2b7a0cull
//   0x320a1fa19a2de89bull -> 0x6196ca6ac4307d44ull
//   0x6d23c061b62b0587ull -> 0xfa3f596e54a6a2d9ull
//   0x320a1fa19a2de89bull -> 0x6196ca6ac4307d44ull
//   0xba3909018a94fe9aull -> 0xaeb3c8bb38c92e21ull
//   0x9053a3e1c794a87aull -> 0x05044fe14ec47c7bull
//   0x5432d4eafd5d081aull -> 0xf78047d4ca0b9569ull
//   0xba3909018a94fe9aull -> 0xaeb3c8bb38c92e21ull
//   0x5432d4eafd5d081aull -> 0xf78047d4ca0b9569ull
// expectation corrected (#1248: market cascade depth of a working placement and market fill depth of the execution
// adapter, each folded into the broker-state hash only when non-zero; 2 rows, in 1 scenario without the magnifier):
// Random40 keeps its trades, final hash and counts. Harvested on 3ce2df70:
//   Random40/0/0: boundary 0xd485b81375cd20a9ull -> 0x22be893a0f1a4823ull
//   Random40/0/1: boundary 0xd485b81375cd20a9ull -> 0x22be893a0f1a4823ull; rows 0x556ded2e861a9c1dull -> 0x578b21d31b4e557bull
// expectation corrected (6 of 276 rows, in 3 Random scenarios), harvested on 03f33fa1:
// 6 rows, in Random24, Random32 and Random35 without the magnifier:
//   Random24/0/1: boundary 0xbef956a6bbe66bc8ull -> 0xa6228bcecd4cb8ddull; rows 0x2b8f738d040ab9c5ull -> 0xd08fb87f19cb1cd6ull; trades 0xcdafd09a1c076093ull -> 0x9bf1bccf565c47f4ull; final 0xd61c88651f06677aull -> 0x9bbf420514a295d6ull. No TradingView side: live-handle order after a same-bar limit re-price (#1366); no fill moves; restored by the follow-up fix
//   Random24/0/0: boundary 0xbef956a6bbe66bc8ull -> 0xa6228bcecd4cb8ddull; trades 0xcdafd09a1c076093ull -> 0x9bf1bccf565c47f4ull; final 0xd61c88651f06677aull -> 0x9bbf420514a295d6ull. No TradingView side: live-handle order after a same-bar limit re-price (#1366); no fill moves; restored by the follow-up fix
//   Random32/0/1: boundary 0xe4499e4077159d23ull -> 0x1b8cb12f7020eab1ull; rows 0x9e6c022fd98ae293ull -> 0xc22ce4198100e163ull; trades 0x28c568aab096b3f4ull -> 0x7ba8168197042fd2ull; final 0x3a64ea7812ccfcb0ull -> 0xaa1615d2092adf65ull. No TradingView side: live-handle order after a same-bar limit re-price (#1366); no fill moves; restored by the follow-up fix
//   Random32/0/0: boundary 0xe4499e4077159d23ull -> 0x1b8cb12f7020eab1ull; trades 0x28c568aab096b3f4ull -> 0x7ba8168197042fd2ull; final 0x3a64ea7812ccfcb0ull -> 0xaa1615d2092adf65ull. No TradingView side: live-handle order after a same-bar limit re-price (#1366); no fill moves; restored by the follow-up fix
//   Random35/0/1: harvested with PINEFORGE_QUIET_BAR_HARVEST on this revert. No TradingView side: engine digest on this tree (#1366)
//   Random35/0/0: harvested with PINEFORGE_QUIET_BAR_HARVEST on this revert. No TradingView side: engine digest on this tree (#1366)
// expectation corrected (#1403, 4 of 276 rows, in Random02 and Random40 without the magnifier), harvested on 958350ed
// with #1403:
//   Random02/0/1: boundary 0x952f28655de1389cull -> 0x95013f0e0f27c70cull; rows 0x07cbe7daaf70eb70ull -> 0x89c2e6a7c01ccddeull; trades 0xa5f7b39ac1cff5f9ull -> 0x6bea7daf4c5d3ee0ull; final 0x921747cc44c7b6ddull -> 0x476dd331133bc3a0ull
//   Random02/0/0: boundary 0x952f28655de1389cull -> 0x95013f0e0f27c70cull; trades 0xa5f7b39ac1cff5f9ull -> 0x6bea7daf4c5d3ee0ull; final 0x921747cc44c7b6ddull -> 0x476dd331133bc3a0ull
//   Random40/0/1: boundary 0x22be893a0f1a4823ull -> 0x177b76db256247d4ull; rows 0x578b21d31b4e557bull -> 0x6661fcd5063ca14full; trades 0x4e6e4b20553deff4ull -> 0xff5b98d9a9e2f729ull; final 0x5e7027c0f8731ac9ull -> 0xe304ee3fde654a8cull; boundary_count 78 -> 79
//   Random40/0/0: boundary 0x22be893a0f1a4823ull -> 0x177b76db256247d4ull; trades 0x4e6e4b20553deff4ull -> 0xff5b98d9a9e2f729ull; final 0x5e7027c0f8731ac9ull -> 0xe304ee3fde654a8cull; boundary_count 78 -> 79
// In each, the first callback that differs is a fill recalculation (Random02 at bar 14, Random40 at bar 13), and its
// only changed event is the close_all's AcceptedEvent ("__close__", born in that recalculation): before #1403 a
// market close that waited for the next bar's open, now a stop at 102.75 (Random02) or a limit at 109.5 (Random40),
// the next point of the bar's path. TradingView reading: #1403, "TradingView: `close_all` closes the remaining contracts within the same bar, at the bar's next price point after the fill."
// expectation corrected (#1346, 16 of 276 rows, in 4 Random scenarios): a default percent-of-equity limit entry for a
// long position is now sized when it is placed, is refused there when its margin does not fit, and keeps that size when
// it fills; a short entry keeps the existing sizing. The 4 scenarios that draw such a long entry move, and in each the
// first change follows one, at its size (Random06, Random20) or at its call (Random35, Random38). Every other row
// keeps its values. No TradingView side: engine digest and count on this tree (#1346):
//   Random06/0/1: boundary 0x73a975a4262656beull -> 0xce7e2d22983910eeull; rows 0xc3cf048e5535c0c6ull -> 0xf2cc28c30d5f42d3ull; trades 0xbc46145106f7e14eull -> 0x21c4e43b921f408cull; final 0x7234d071d9cbe177ull -> 0x6a533fdd1ca60a73ull
//   Random06/0/0: boundary 0x73a975a4262656beull -> 0xce7e2d22983910eeull; trades 0xbc46145106f7e14eull -> 0x21c4e43b921f408cull; final 0x7234d071d9cbe177ull -> 0x6a533fdd1ca60a73ull
//   Random06/1/1: boundary 0xddf70039557aedf2ull -> 0x29f53eac7ed4fe56ull; rows 0x59e06506446f8ad6ull -> 0xc3c9993165d43638ull; trades 0x9b39b4ca32605ce2ull -> 0x946e78fe5c74ff1dull; final 0xcdf3a1f59cce8750ull -> 0xf8cdd2c89e367935ull
//   Random06/1/0: boundary 0xddf70039557aedf2ull -> 0x29f53eac7ed4fe56ull; trades 0x9b39b4ca32605ce2ull -> 0x946e78fe5c74ff1dull; final 0xcdf3a1f59cce8750ull -> 0xf8cdd2c89e367935ull
//   Random20/0/1: boundary 0xad76c0ada2904c75ull -> 0x8d2d18958389e313ull; rows 0x902ad349aba90711ull -> 0x933d35348cac1202ull; trades 0xe6b286a12f3f76f6ull -> 0x0edb91440d1ab0ffull; final 0xfaee6839e6cfee89ull -> 0x589517c6591149b3ull
//   Random20/0/0: boundary 0xad76c0ada2904c75ull -> 0x8d2d18958389e313ull; trades 0xe6b286a12f3f76f6ull -> 0x0edb91440d1ab0ffull; final 0xfaee6839e6cfee89ull -> 0x589517c6591149b3ull
//   Random20/1/1: boundary 0xd6b3bb401331d72dull -> 0xb710eae3677c47aeull; rows 0x070c179e670b2524ull -> 0x1e6898ce97f7a36cull; trades 0x80ae377c7dba0900ull -> 0x17a4e44afc47f30aull; final 0x7604eb1e5f48ade4ull -> 0x9c86a6c0e10b18afull
//   Random20/1/0: boundary 0xd6b3bb401331d72dull -> 0xb710eae3677c47aeull; trades 0x80ae377c7dba0900ull -> 0x17a4e44afc47f30aull; final 0x7604eb1e5f48ade4ull -> 0x9c86a6c0e10b18afull
//   Random35/0/1: boundary 0x0575d93ac92195c5ull -> 0x036ebebceef8dfbbull; rows 0x3528352ed3573ea6ull -> 0x798de0206b91df61ull; trades 0xca9d4266c6ef640eull -> 0xc57a361b1b9363f7ull; final 0x701226d0ceb4679eull -> 0x3092c39c5bff24a7ull
//   Random35/0/0: boundary 0x0575d93ac92195c5ull -> 0x036ebebceef8dfbbull; trades 0xca9d4266c6ef640eull -> 0xc57a361b1b9363f7ull; final 0x701226d0ceb4679eull -> 0x3092c39c5bff24a7ull
//   Random35/1/1: boundary 0x5a919e8223a06dbdull -> 0x107ba97810da6b1eull; rows 0x243e2cd433fd7ddeull -> 0xa62b5f57c4278e17ull; trades 0xc7485b150ea50d95ull -> 0xcc6af214547892baull; final 0x90331557c8403ddbull -> 0x7bda7194aa00b3b9ull
//   Random35/1/0: boundary 0x5a919e8223a06dbdull -> 0x107ba97810da6b1eull; trades 0xc7485b150ea50d95ull -> 0xcc6af214547892baull; final 0x90331557c8403ddbull -> 0x7bda7194aa00b3b9ull
//   Random38/0/1: boundary 0xb7a0f610f3589171ull -> 0x6a04e180b26cd1fdull; rows 0xc6838937cca3f022ull -> 0x2f304317e9cd04f9ull; trades 0x54a52d324e3f9a97ull -> 0x82cef38d4688f0b7ull; final 0x92a7d2b3be6abbfbull -> 0xe8d1cb1bb623a046ull; trade_count 9 -> 8
//   Random38/0/0: boundary 0xb7a0f610f3589171ull -> 0x6a04e180b26cd1fdull; trades 0x54a52d324e3f9a97ull -> 0x82cef38d4688f0b7ull; final 0x92a7d2b3be6abbfbull -> 0xe8d1cb1bb623a046ull; trade_count 9 -> 8
//   Random38/1/1: boundary 0x536a765fa1818399ull -> 0x71ae99b1abd35d1full; rows 0xda1660acb98683d7ull -> 0x86854b71cae0e65bull; trades 0x4ed413fc5eea0530ull -> 0x388f5037a9d0796aull; final 0x3ce0d5a838a925b7ull -> 0x31c76a530bd09989ull; trade_count 9 -> 8
//   Random38/1/0: boundary 0x536a765fa1818399ull -> 0x71ae99b1abd35d1full; trades 0x4ed413fc5eea0530ull -> 0x388f5037a9d0796aull; final 0x3ce0d5a838a925b7ull -> 0x31c76a530bd09989ull; trade_count 9 -> 8
// expectation corrected (#1265, 48 of 276 rows, in CloseOrders and 23 Random scenarios with the magnifier), harvested
// with PINEFORGE_QUIET_BAR_HARVEST on e5ded677 (every row equal to the table) and on fb0e7ccb with #1265:
//   CloseOrders/1/1: boundary 0x22b0f67285324fabull -> 0x143639271d267166ull; rows 0x9c3b830537db3f3full -> 0x234dabce4c454e49ull; trades 0x30d51e9c8069ca8full -> 0x61426583c5cf1a23ull; final 0xcf119fddc40fdaf1ull -> 0xe8dc0ebb63a95fe9ull
//   CloseOrders/1/0: boundary 0x22b0f67285324fabull -> 0x143639271d267166ull; trades 0x30d51e9c8069ca8full -> 0x61426583c5cf1a23ull; final 0xcf119fddc40fdaf1ull -> 0xe8dc0ebb63a95fe9ull
//   Random03/1/1: boundary 0xd2a49aa235dbd7f3ull -> 0x95e331b515f5cfdcull; rows 0xd8a6497e24cee02dull -> 0xac309bbbe50b50f8ull; trades 0x8ad8e8ad5e46f6acull -> 0x6ed2b968ae7e07fcull; final 0x453cba533c87e0beull -> 0x5b962d2e02b61401ull
//   Random03/1/0: boundary 0xd2a49aa235dbd7f3ull -> 0x95e331b515f5cfdcull; trades 0x8ad8e8ad5e46f6acull -> 0x6ed2b968ae7e07fcull; final 0x453cba533c87e0beull -> 0x5b962d2e02b61401ull
//   Random07/1/1: boundary 0xbc725ad9cc1aaad5ull -> 0x89daa7036b161188ull; rows 0xf7d609a943eeb3d0ull -> 0xae1ea02a99ec071cull; trades 0xafe8bad5c72719ebull -> 0x67ce7c56c16f12a7ull; final 0xfcd1ddcdde12ddd8ull -> 0x66b2cd4bee3d9995ull
//   Random07/1/0: boundary 0xbc725ad9cc1aaad5ull -> 0x89daa7036b161188ull; trades 0xafe8bad5c72719ebull -> 0x67ce7c56c16f12a7ull; final 0xfcd1ddcdde12ddd8ull -> 0x66b2cd4bee3d9995ull
//   Random09/1/1: boundary 0xd344cdcf255777c2ull -> 0x58ef357aa8482226ull; rows 0x4b02f9f267aab96dull -> 0xb6e7af5f38df5dafull; trades 0x86b2bbc1465372d7ull -> 0xcda6a598aa82b5f0ull; final 0xa755ecb9a4b17faaull -> 0x3bf95a79523f3fbaull
//   Random09/1/0: boundary 0xd344cdcf255777c2ull -> 0x58ef357aa8482226ull; trades 0x86b2bbc1465372d7ull -> 0xcda6a598aa82b5f0ull; final 0xa755ecb9a4b17faaull -> 0x3bf95a79523f3fbaull
//   Random11/1/1: boundary 0xafdbd391f28e0ecfull -> 0x09ce444f4c2dd4f5ull; rows 0xf8d9045f7249b8a3ull -> 0x7661f53d958ea684ull; trades 0x304dc49cb031a8fdull -> 0x2f92b1af8d2cfafcull; final 0xdb3cce22e43cdd40ull -> 0xba15733c6a5a459eull
//   Random11/1/0: boundary 0xafdbd391f28e0ecfull -> 0x09ce444f4c2dd4f5ull; trades 0x304dc49cb031a8fdull -> 0x2f92b1af8d2cfafcull; final 0xdb3cce22e43cdd40ull -> 0xba15733c6a5a459eull
//   Random13/1/1: boundary 0xb249985ce432d6aaull -> 0x0645c8d6764bd620ull; rows 0x5ec9a7dfd9e5b8ffull -> 0x233a8a2dbcdbcdcfull; trades 0xb3e3251fdef3358cull -> 0x3c2889e87e788069ull; final 0xa74b39ea20e9974full -> 0x0a3df8fa4864a21bull
//   Random13/1/0: boundary 0xb249985ce432d6aaull -> 0x0645c8d6764bd620ull; trades 0xb3e3251fdef3358cull -> 0x3c2889e87e788069ull; final 0xa74b39ea20e9974full -> 0x0a3df8fa4864a21bull
//   Random14/1/1: boundary 0x4b6ca0b500775f29ull -> 0x9422c7a7eeb06246ull; rows 0x30fff17d4d3b61f7ull -> 0x07385a944e4b3a58ull; trades 0x879027b016ec23fcull -> 0x4e8d14373274d558ull; final 0x8b2625b02eb7c5c1ull -> 0xadd53efd73aea7f5ull
//   Random14/1/0: boundary 0x4b6ca0b500775f29ull -> 0x9422c7a7eeb06246ull; trades 0x879027b016ec23fcull -> 0x4e8d14373274d558ull; final 0x8b2625b02eb7c5c1ull -> 0xadd53efd73aea7f5ull
//   Random15/1/1: boundary 0x55bbc47eea40ab79ull -> 0x5cae3c239c0defa6ull; rows 0x48afc0197601bf4cull -> 0x2d904ef1761727d9ull; trades 0x88c7a51738c610b6ull -> 0x73fc0e30e0e38516ull; final 0x0ca3c87c96554275ull -> 0x9f1b6d4685f3d7f6ull
//   Random15/1/0: boundary 0x55bbc47eea40ab79ull -> 0x5cae3c239c0defa6ull; trades 0x88c7a51738c610b6ull -> 0x73fc0e30e0e38516ull; final 0x0ca3c87c96554275ull -> 0x9f1b6d4685f3d7f6ull
//   Random16/1/1: boundary 0x49a7844ded688fbdull -> 0x0404fa296a2262faull; rows 0x4ea1b4f7b8a8e64cull -> 0x3e3e582ccbe5c60bull; trades 0xe0b0e7cbf08a5214ull -> 0x06ed58db389781aaull; final 0x41eb9aa6d70f26e7ull -> 0x6c352711c788dbe5ull
//   Random16/1/0: boundary 0x49a7844ded688fbdull -> 0x0404fa296a2262faull; trades 0xe0b0e7cbf08a5214ull -> 0x06ed58db389781aaull; final 0x41eb9aa6d70f26e7ull -> 0x6c352711c788dbe5ull
//   Random19/1/1: boundary 0xd1bc1389d21791efull -> 0x020759aa37f6f090ull; rows 0x33ae68bd1b810a81ull -> 0xdaf0e2dc0cd15d95ull; trades 0x558e746263f57210ull -> 0x64b2d741e37ee3e1ull; final 0x0a80ec0bfbdd9758ull -> 0x0162d4c630515dccull
//   Random19/1/0: boundary 0xd1bc1389d21791efull -> 0x020759aa37f6f090ull; trades 0x558e746263f57210ull -> 0x64b2d741e37ee3e1ull; final 0x0a80ec0bfbdd9758ull -> 0x0162d4c630515dccull
//   Random21/1/1: boundary 0x82865492eeaa624eull -> 0x0e6f861c5bf6ef25ull; rows 0x1d5b5044f46a75aaull -> 0xb2218d3267453447ull; trades 0x6fea68624a5971ccull -> 0x5d8743ec5b90eb5full; final 0x71a1143ce9475ecbull -> 0x994803a5b4835f5eull
//   Random21/1/0: boundary 0x82865492eeaa624eull -> 0x0e6f861c5bf6ef25ull; trades 0x6fea68624a5971ccull -> 0x5d8743ec5b90eb5full; final 0x71a1143ce9475ecbull -> 0x994803a5b4835f5eull
//   Random25/1/1: boundary 0xd3b613ae13e7e336ull -> 0xf5ef377bb61a0052ull; rows 0x2ce397dbff17b8efull -> 0x202e7044c3392cd9ull; trades 0xdb6660f55ead69e5ull -> 0xc898dcb54fde7de0ull; final 0xf1da9b1568b1cf81ull -> 0x8f0dba3e5cb3c4f0ull
//   Random25/1/0: boundary 0xd3b613ae13e7e336ull -> 0xf5ef377bb61a0052ull; trades 0xdb6660f55ead69e5ull -> 0xc898dcb54fde7de0ull; final 0xf1da9b1568b1cf81ull -> 0x8f0dba3e5cb3c4f0ull
//   Random26/1/1: boundary 0xcb02d86667dcd1bfull -> 0xcc4d1bf36213e329ull; rows 0x42df94c793aca6c3ull -> 0x8695c3b53a99c1e1ull; trades 0x5677e7c18b2b7f5dull -> 0x38c84d9283ec2055ull; final 0xc11c5b4d8228a46cull -> 0xb45b99880a6b740cull
//   Random26/1/0: boundary 0xcb02d86667dcd1bfull -> 0xcc4d1bf36213e329ull; trades 0x5677e7c18b2b7f5dull -> 0x38c84d9283ec2055ull; final 0xc11c5b4d8228a46cull -> 0xb45b99880a6b740cull
//   Random27/1/1: boundary 0x51ef9b22be862a57ull -> 0xe0986f86159f30f2ull; rows 0xbd3a8cb88162156bull -> 0x99d1e81033938791ull; trades 0xd3688d6b0207e217ull -> 0x52ab6af8447acd3bull; final 0xe71505becaac47bfull -> 0xf6beeb60d62f7b02ull
//   Random27/1/0: boundary 0x51ef9b22be862a57ull -> 0xe0986f86159f30f2ull; trades 0xd3688d6b0207e217ull -> 0x52ab6af8447acd3bull; final 0xe71505becaac47bfull -> 0xf6beeb60d62f7b02ull
//   Random28/1/1: boundary 0x56fafb04db182c4aull -> 0xeca8e760fc49e1f3ull; rows 0xae9dbd4b7728978eull -> 0x46e8de518ecbf469ull; trades 0x8f443e3d6a9a42eeull -> 0x4951a126adc25fb5ull; final 0x4311b649a42f5eaaull -> 0x49fa85706ee13549ull
//   Random28/1/0: boundary 0x56fafb04db182c4aull -> 0xeca8e760fc49e1f3ull; trades 0x8f443e3d6a9a42eeull -> 0x4951a126adc25fb5ull; final 0x4311b649a42f5eaaull -> 0x49fa85706ee13549ull
//   Random31/1/1: boundary 0x3d49e9a2f2c74014ull -> 0x8d6d2437ea273bf1ull; rows 0xda6073293d8295b8ull -> 0xa4db7563b72c9025ull; trades 0x9699173d7f3da1dfull -> 0xb65d332cf18d9422ull; final 0xe6518f6678cfc624ull -> 0xcfa35a94f32c50f1ull
//   Random31/1/0: boundary 0x3d49e9a2f2c74014ull -> 0x8d6d2437ea273bf1ull; trades 0x9699173d7f3da1dfull -> 0xb65d332cf18d9422ull; final 0xe6518f6678cfc624ull -> 0xcfa35a94f32c50f1ull
//   Random32/1/1: boundary 0x9de9fd42586c0024ull -> 0x4d19b9c7aaa3fee8ull; rows 0x1594ce683c042b23ull -> 0xa384ab148b7b3810ull; trades 0x31ca7f6e9e28a233ull -> 0xd926664b89cf0693ull; final 0x62c50c6f08441d7dull -> 0x276e000cee5b0f54ull
//   Random32/1/0: boundary 0x9de9fd42586c0024ull -> 0x4d19b9c7aaa3fee8ull; trades 0x31ca7f6e9e28a233ull -> 0xd926664b89cf0693ull; final 0x62c50c6f08441d7dull -> 0x276e000cee5b0f54ull
//   Random33/1/1: boundary 0xb606e90fbab6523dull -> 0xc590fc56b5b3e5c4ull; rows 0x4d9abc7db5bffd82ull -> 0x5fcc273e2789ebeaull; trades 0x21d4eb1d598303c7ull -> 0xb4d21ef0c281abcaull; final 0x4e7f463eabb9a202ull -> 0x5918033e289d4578ull
//   Random33/1/0: boundary 0xb606e90fbab6523dull -> 0xc590fc56b5b3e5c4ull; trades 0x21d4eb1d598303c7ull -> 0xb4d21ef0c281abcaull; final 0x4e7f463eabb9a202ull -> 0x5918033e289d4578ull
//   Random35/1/1: boundary 0x107ba97810da6b1eull -> 0x518565eff829aa6bull; rows 0xa62b5f57c4278e17ull -> 0x4c723e354759ac52ull; trades 0xcc6af214547892baull -> 0x3b98dff7e400df60ull; final 0x7bda7194aa00b3b9ull -> 0x7eb02354309834a4ull
//   Random35/1/0: boundary 0x107ba97810da6b1eull -> 0x518565eff829aa6bull; trades 0xcc6af214547892baull -> 0x3b98dff7e400df60ull; final 0x7bda7194aa00b3b9ull -> 0x7eb02354309834a4ull
//   Random38/1/1: boundary 0x71ae99b1abd35d1full -> 0xd31a45cd3c8a2559ull; rows 0x86854b71cae0e65bull -> 0x1ff06e380530aee4ull; trades 0x388f5037a9d0796aull -> 0x82cef38d4688f0b7ull; final 0x31c76a530bd09989ull -> 0x7bde0ae67b49fd7cull
//   Random38/1/0: boundary 0x71ae99b1abd35d1full -> 0xd31a45cd3c8a2559ull; trades 0x388f5037a9d0796aull -> 0x82cef38d4688f0b7ull; final 0x31c76a530bd09989ull -> 0x7bde0ae67b49fd7cull
//   Random42/1/1: boundary 0x9bf09ce4c55575f3ull -> 0x52c81b6a0df85701ull; rows 0xbc9a0f81625c57f6ull -> 0x392c404ee8230a6bull; trades 0x94996084afe2c9caull -> 0xb35149b96c761c0bull; final 0x425f2ffcb0b423efull -> 0x464e9bf13437971aull
//   Random42/1/0: boundary 0x9bf09ce4c55575f3ull -> 0x52c81b6a0df85701ull; trades 0x94996084afe2c9caull -> 0xb35149b96c761c0bull; final 0x425f2ffcb0b423efull -> 0x464e9bf13437971aull
//   Random43/1/1: boundary 0x461e8e71ada6ee49ull -> 0x09fbad425d273a41ull; rows 0x55e4f53f3f1a444eull -> 0x80227c0ef10ff3d1ull; trades 0x0c35e427d6c0e557ull -> 0x8a290002ba9335b6ull; final 0xde63ae01d9256e98ull -> 0x4c7f7828d055f8f5ull
//   Random43/1/0: boundary 0x461e8e71ada6ee49ull -> 0x09fbad425d273a41ull; trades 0x0c35e427d6c0e557ull -> 0x8a290002ba9335b6ull; final 0xde63ae01d9256e98ull -> 0x4c7f7828d055f8f5ull
//   Random47/1/1: boundary 0x7214e0aa4859d381ull -> 0x1e8f832533c16874ull; rows 0xf36be366cdda4384ull -> 0x522184a82173409aull; trades 0x92b4711488155368ull -> 0x522497c980811fd9ull; final 0xcd73d0fa02922140ull -> 0x99f4b6814e8099aeull
//   Random47/1/0: boundary 0x7214e0aa4859d381ull -> 0x1e8f832533c16874ull; trades 0x92b4711488155368ull -> 0x522497c980811fd9ull; final 0xcd73d0fa02922140ull -> 0x99f4b6814e8099aeull
//   Random48/1/1: boundary 0x94cfd353232fa3efull -> 0xb39ac12442eaedb7ull; rows 0x7ebf9a25b175252bull -> 0x2173416fc84e0edeull; trades 0x8b53eb372127c9fbull -> 0x935393ec134d3933ull; final 0xb2108f21c89b82baull -> 0x2f58a68c1377a208ull
//   Random48/1/0: boundary 0x94cfd353232fa3efull -> 0xb39ac12442eaedb7ull; trades 0x8b53eb372127c9fbull -> 0x935393ec134d3933ull; final 0xb2108f21c89b82baull -> 0x2f58a68c1377a208ull
//     #1265 (a limit priced inside the bar that a later sample of the magnifier's synthesized one-price path crosses):
//     a strategy.order limit and the limit leg of a strategy.exit now fill at their own price, as entry limits already
//     did, not at the crossing sample's price. Only runs with the magnifier move, and no count changes. No TradingView
//     side: engine digests on this tree.
// expectation corrected (members merged since the last re-record, 4 of 276 rows, in Random17 without the magnifier
// and Random43 with it), harvested with PINEFORGE_QUIET_BAR_HARVEST on this tree:
//   Random17/0/1: boundary 0x774c223a7d6c082cull -> 0x815491fdf0d10708ull; rows 0xd3f7ded023b92ac2ull -> 0x64f5aa2a3aa7fde2ull; trades 0xae7b35c71e310fbaull -> 0xe74646e9146ec0dbull; final 0x12c3c773a63a15e6ull -> 0xe1be378abc7a0f5aull; boundary_count 50 -> 51; trade_count 2 -> 3
//   Random17/0/0: boundary 0x774c223a7d6c082cull -> 0x815491fdf0d10708ull; trades 0xae7b35c71e310fbaull -> 0xe74646e9146ec0dbull; final 0x12c3c773a63a15e6ull -> 0xe1be378abc7a0f5aull; boundary_count 50 -> 51; trade_count 2 -> 3
//   Random43/1/1: boundary 0x09fbad425d273a41ull -> 0xb57e1193eb39de09ull; rows 0x80227c0ef10ff3d1ull -> 0xfba405828e716272ull; trades 0x8a290002ba9335b6ull -> 0x43ec07e78bf13bc5ull; final 0x4c7f7828d055f8f5ull -> 0x6735b5978b173896ull
//   Random43/1/0: boundary 0x09fbad425d273a41ull -> 0xb57e1193eb39de09ull; trades 0x8a290002ba9335b6ull -> 0x43ec07e78bf13bc5ull; final 0x4c7f7828d055f8f5ull -> 0x6735b5978b173896ull
//     A member change between the last re-record and this tree: the trades of Random17 move (a third trade); the
//     Random43 values are hash folds, with counts unchanged. No TradingView side: engine digests on this tree.
// expectation corrected (#1302, 4 of 276 rows, in 1 Random scenario): a default percent-of-equity short limit
// entry that rests and then fills above its limit, where the bar opens past it, is now sized on its rounded limit
// with the equity of its call, as a resting buy limit is (#1346); a marketable or touched short limit keeps the
// existing sizing. The one scenario that draws such a fill moves, and its first change is that fill's size
// (Random06). Every other row keeps its values. No TradingView side: engine digest and count on this tree (#1302):
//   Random06/0/1: boundary 0xce7e2d22983910eeull -> 0x4da834a86e2bec04ull; rows 0xf2cc28c30d5f42d3ull -> 0x5f0b3b85769fdc94ull; trades 0x21c4e43b921f408cull -> 0x0cbdce8837125d8dull; final 0x6a533fdd1ca60a73ull -> 0x0b5addec3a6136a2ull
//   Random06/0/0: boundary 0xce7e2d22983910eeull -> 0x4da834a86e2bec04ull; trades 0x21c4e43b921f408cull -> 0x0cbdce8837125d8dull; final 0x6a533fdd1ca60a73ull -> 0x0b5addec3a6136a2ull
//   Random06/1/1: boundary 0x29f53eac7ed4fe56ull -> 0x96e2a2a56df3cfb8ull; rows 0xc3c9993165d43638ull -> 0x77b0659cc02e7a6full; trades 0x946e78fe5c74ff1dull -> 0xeff9238ba5d814a5ull; final 0xf8cdd2c89e367935ull -> 0x934211cbfd92854bull
//   Random06/1/0: boundary 0x29f53eac7ed4fe56ull -> 0x96e2a2a56df3cfb8ull; trades 0x946e78fe5c74ff1dull -> 0xeff9238ba5d814a5ull; final 0xf8cdd2c89e367935ull -> 0x934211cbfd92854bull
// expectation corrected (kPinned, 272 of 276 rows), because the adapter
// includes the requested exit percentage in its placement and exit state.
// The source fold, recorded hash rows and final broker hash moved; trade
// digests (including fills and P&L) and all three counts did not move.
// expectation corrected (#900 account-currency conversion, 2 of 276 rows, in AccountFx without the
// magnifier), because these runs hold a long under a timestamped account FX series and #900 converts
// their account-currency values through it. Harvested with PINEFORGE_QUIET_BAR_HARVEST on 14322393
// (every row equal to the table) and on 03666f33 with #900. The boundary digest and all three counts
// stay; the other 274 runs are unchanged:
//   AccountFx/0/1: rows 0xda02f0952530cffdull -> 0x6f487ae9a9d303b5ull; trades 0x3b853d0c008c3078ull -> 0x6fad55c92ec2de28ull; final 0xff029d83a1023955ull -> 0x41abff67514016feull
//   AccountFx/0/0: trades 0x3b853d0c008c3078ull -> 0x6fad55c92ec2de28ull; final 0xff029d83a1023955ull -> 0x41abff67514016feull
// expectation corrected (#1485, 4 of 276 rows), harvested with PINEFORGE_QUIET_BAR_HARVEST on this
// tree:
//   Random15/0/1: boundary 0x719136d1acb01b64ull -> 0x4214fbd6bd2653cfull; rows 0x1a35b5f4e0c1c871ull -> 0xc2d99f2b7a58677aull; trades 0x96823ee0c1fc9372ull -> 0xdded228a32e2a9e0ull; final 0xa507974b26000c15ull -> 0xe9bd419b7c436c5bull
//   Random15/0/0: boundary 0x719136d1acb01b64ull -> 0x4214fbd6bd2653cfull; trades 0x96823ee0c1fc9372ull -> 0xdded228a32e2a9e0ull; final 0xa507974b26000c15ull -> 0xe9bd419b7c436c5bull
//   Random15/1/1: boundary 0x9b80251da5a0c235ull -> 0x34be9254e4e07416ull; rows 0x51ec9d4b7808d097ull -> 0x037d699ba4e4cdf5ull; trades 0x73fc0e30e0e38516ull -> 0xb413a1f1b1d106fcull; final 0x086be07637ec4d52ull -> 0xc90b5d8388477acaull
//   Random15/1/0: boundary 0x9b80251da5a0c235ull -> 0x34be9254e4e07416ull; trades 0x73fc0e30e0e38516ull -> 0xb413a1f1b1d106fcull; final 0x086be07637ec4d52ull -> 0xc90b5d8388477acaull
//     A stop entry that reverses the held side now keeps its place ahead of the old side's later exit
//     legs at one point of a bar, and the old side's own stop leg that the fill reaches opens its own lot on
//     the new side. Every other row keeps its values. No TradingView side: engine digests on this tree.
constexpr Pinned kPinned[] = {
    {"Quiet", 0, 1, 0x6486974c8aa22a4dull, 0x75fef146c22067f9ull, 0x47fe0d7eaf8e51e3ull, 0x794360eb0dadec3aull, 40, 40, 0},
    {"Quiet", 0, 0, 0x6486974c8aa22a4dull, 0x14650fb0739d0383ull, 0x47fe0d7eaf8e51e3ull, 0x794360eb0dadec3aull, 40, 0, 0},
    {"Quiet", 1, 1, 0x849377a35b5c03d9ull, 0xf2f48a87ad21b2f1ull, 0x47fe0d7eaf8e51e3ull, 0xa199af4adecb8e48ull, 40, 40, 0},
    {"Quiet", 1, 0, 0x849377a35b5c03d9ull, 0x14650fb0739d0383ull, 0x47fe0d7eaf8e51e3ull, 0xa199af4adecb8e48ull, 40, 0, 0},
    {"HoldLongFull", 0, 1, 0x3fc3d4468b170914ull, 0x20852a0561eb3ba2ull, 0xa32454de68248651ull, 0xfd7dae57e67327dcull, 40, 40, 1},
    {"HoldLongFull", 0, 0, 0x3fc3d4468b170914ull, 0x14650fb0739d0383ull, 0xa32454de68248651ull, 0xfd7dae57e67327dcull, 40, 0, 1},
    {"HoldLongFull", 1, 1, 0x5a75391e222a6d28ull, 0x65b1925a981cc312ull, 0xa32454de68248651ull, 0xa817b066dbcca5ccull, 40, 40, 1},
    {"HoldLongFull", 1, 0, 0x5a75391e222a6d28ull, 0x14650fb0739d0383ull, 0xa32454de68248651ull, 0xa817b066dbcca5ccull, 40, 0, 1},
    {"MarginCalls", 0, 1, 0x5c2668f0bce2fed8ull, 0x055c9d5f977cd798ull, 0x259f52c0c76aafe9ull, 0x26276847835d443full, 36, 36, 3},
    {"MarginCalls", 0, 0, 0x5c2668f0bce2fed8ull, 0x14650fb0739d0383ull, 0x259f52c0c76aafe9ull, 0x26276847835d443full, 36, 0, 3},
    {"MarginCalls", 1, 1, 0x680e5db9cc23a00full, 0xb66b6890829d8270ull, 0x92cc9a49e414ed25ull, 0x98c80fdb946354aaull, 36, 36, 2},
    {"MarginCalls", 1, 0, 0x680e5db9cc23a00full, 0x14650fb0739d0383ull, 0x92cc9a49e414ed25ull, 0x98c80fdb946354aaull, 36, 0, 2},
    {"MarginCallCycles", 0, 1, 0x7b8fc470c62a81fcull, 0x62691010b55b32a9ull, 0x657a702082e43f34ull, 0x26af7bbb2e2f7ed3ull, 64, 64, 1},
    {"MarginCallCycles", 0, 0, 0x7b8fc470c62a81fcull, 0x14650fb0739d0383ull, 0x657a702082e43f34ull, 0x26af7bbb2e2f7ed3ull, 64, 0, 1},
    {"MarginCallCycles", 1, 1, 0xa2e1938cf5a8295bull, 0xe717483dab79f875ull, 0x9b23f7fef31dec0cull, 0x8da35b495fc46ca1ull, 64, 64, 3},
    {"MarginCallCycles", 1, 0, 0xa2e1938cf5a8295bull, 0x14650fb0739d0383ull, 0x9b23f7fef31dec0cull, 0x8da35b495fc46ca1ull, 64, 0, 3},
    {"Bracket", 0, 1, 0x85e23fee580ff340ull, 0x996fdc77d09d3150ull, 0xc17c8a18143849dcull, 0x76f21a16d15a8685ull, 48, 48, 1},
    {"Bracket", 0, 0, 0x85e23fee580ff340ull, 0x14650fb0739d0383ull, 0xc17c8a18143849dcull, 0x76f21a16d15a8685ull, 48, 0, 1},
    {"Bracket", 1, 1, 0xb235964e0ddd56f1ull, 0xc8db206c7d15f67dull, 0xd474aeacc0bce022ull, 0x92dc4418fedf656aull, 48, 48, 1},
    {"Bracket", 1, 0, 0xb235964e0ddd56f1ull, 0x14650fb0739d0383ull, 0xd474aeacc0bce022ull, 0x92dc4418fedf656aull, 48, 0, 1},
    {"Trail", 0, 1, 0x9b44c220cdcd10c3ull, 0x06f8444e01926614ull, 0xd244c7dc0fdc94a1ull, 0x704544ca975a47a4ull, 48, 48, 1},
    {"Trail", 0, 0, 0x9b44c220cdcd10c3ull, 0x14650fb0739d0383ull, 0xd244c7dc0fdc94a1ull, 0x704544ca975a47a4ull, 48, 0, 1},
    {"Trail", 1, 1, 0x59411416c9ed0a32ull, 0xfef2000775e0dff1ull, 0xd244c7dc0fdc94a1ull, 0x34c7c9753b1a9a22ull, 48, 48, 1},
    {"Trail", 1, 0, 0x59411416c9ed0a32ull, 0x14650fb0739d0383ull, 0xd244c7dc0fdc94a1ull, 0x34c7c9753b1a9a22ull, 48, 0, 1},
    {"DualStops", 0, 1, 0xde935d4244659758ull, 0xb94d584b1919d1b0ull, 0xb19c9aea35851016ull, 0xda5e37d978c722a3ull, 40, 40, 1},
    {"DualStops", 0, 0, 0xde935d4244659758ull, 0x14650fb0739d0383ull, 0xb19c9aea35851016ull, 0xda5e37d978c722a3ull, 40, 0, 1},
    {"DualStops", 1, 1, 0xca2f7de7ef562b25ull, 0x1934668b81bdcb1aull, 0xb19c9aea35851016ull, 0xff0a0536f9c3838full, 40, 40, 1},
    {"DualStops", 1, 0, 0xca2f7de7ef562b25ull, 0x14650fb0739d0383ull, 0xb19c9aea35851016ull, 0xff0a0536f9c3838full, 40, 0, 1},
    {"InvertedStops", 0, 1, 0xff4c836e50d6105eull, 0x0587fe34cdaba86eull, 0x089245abb04b9cb7ull, 0xbf5c12267ecd24efull, 40, 40, 4},
    {"InvertedStops", 0, 0, 0xff4c836e50d6105eull, 0x14650fb0739d0383ull, 0x089245abb04b9cb7ull, 0xbf5c12267ecd24efull, 40, 0, 4},
    {"InvertedStops", 1, 1, 0xd9437a98d444ce93ull, 0x4b053ccf8060b475ull, 0x089245abb04b9cb7ull, 0x221c7315d779fb96ull, 40, 40, 4},
    {"InvertedStops", 1, 0, 0xd9437a98d444ce93ull, 0x14650fb0739d0383ull, 0x089245abb04b9cb7ull, 0x221c7315d779fb96ull, 40, 0, 4},
    {"ThrottledStopEntry", 0, 1, 0x95394be4ab6f8b21ull, 0xae862efe0f64c3a0ull, 0x0736976e175fe1b0ull, 0x619b7762e9fef801ull, 40, 40, 1},
    {"ThrottledStopEntry", 0, 0, 0x95394be4ab6f8b21ull, 0x14650fb0739d0383ull, 0x0736976e175fe1b0ull, 0x619b7762e9fef801ull, 40, 0, 1},
    {"ThrottledStopEntry", 1, 1, 0x4064faf258edfeedull, 0x76b921951a92c98cull, 0x1a2ebc02c3e477f6ull, 0x975cfb369cca21ecull, 40, 40, 1},
    {"ThrottledStopEntry", 1, 0, 0x4064faf258edfeedull, 0x14650fb0739d0383ull, 0x1a2ebc02c3e477f6ull, 0x975cfb369cca21ecull, 40, 0, 1},
    {"PendingParent", 0, 1, 0xf1888e01f55361c6ull, 0xd75e071cef012203ull, 0x47fe0d7eaf8e51e3ull, 0xf61759296d5e458eull, 40, 40, 0},
    {"PendingParent", 0, 0, 0xf1888e01f55361c6ull, 0x14650fb0739d0383ull, 0x47fe0d7eaf8e51e3ull, 0xf61759296d5e458eull, 40, 0, 0},
    {"PendingParent", 1, 1, 0x939303fabcac9b88ull, 0x555d0db5a95c1014ull, 0x47fe0d7eaf8e51e3ull, 0x9acdef7578cf4fbdull, 40, 40, 0},
    {"PendingParent", 1, 0, 0x939303fabcac9b88ull, 0x14650fb0739d0383ull, 0x47fe0d7eaf8e51e3ull, 0x9acdef7578cf4fbdull, 40, 0, 0},
    {"GappedAdd", 0, 1, 0xdea9fd16ba2f70e2ull, 0x2a8042c076c6580bull, 0x6528238d0771c54eull, 0x432dfa8f333ecf79ull, 40, 40, 2},
    {"GappedAdd", 0, 0, 0xdea9fd16ba2f70e2ull, 0x14650fb0739d0383ull, 0x6528238d0771c54eull, 0x432dfa8f333ecf79ull, 40, 0, 2},
    {"GappedAdd", 1, 1, 0x3899deb3e8619f2bull, 0x71debd47797f609eull, 0x6528238d0771c54eull, 0xd7f4955fd39dfa24ull, 40, 40, 2},
    {"GappedAdd", 1, 0, 0x3899deb3e8619f2bull, 0x14650fb0739d0383ull, 0x6528238d0771c54eull, 0xd7f4955fd39dfa24ull, 40, 0, 2},
    {"DeclinedReversal", 0, 1, 0x9701959025bc61c2ull, 0xec4033e4d091c860ull, 0xc3448bef59024d51ull, 0xeceae5f13e6beb0full, 24, 24, 1},
    {"DeclinedReversal", 0, 0, 0x9701959025bc61c2ull, 0x14650fb0739d0383ull, 0xc3448bef59024d51ull, 0xeceae5f13e6beb0full, 24, 0, 1},
    {"DeclinedReversal", 1, 1, 0xf65ab3d746e75345ull, 0xdaf30a202804f955ull, 0xc3448bef59024d51ull, 0x5e734ec444e77cdbull, 24, 24, 1},
    {"DeclinedReversal", 1, 0, 0xf65ab3d746e75345ull, 0x14650fb0739d0383ull, 0xc3448bef59024d51ull, 0x5e734ec444e77cdbull, 24, 0, 1},
    {"CalcOnFills", 0, 1, 0xf6dbb005c080032bull, 0xf08d0aa13e7a5c37ull, 0x9a1873a3c693b840ull, 0x4c82fe1288f8577bull, 57, 40, 9},
    {"CalcOnFills", 0, 0, 0xf6dbb005c080032bull, 0x14650fb0739d0383ull, 0x9a1873a3c693b840ull, 0x4c82fe1288f8577bull, 57, 0, 9},
    {"CalcOnFills", 1, 1, 0x9a35288fb4021477ull, 0xd6971434183fb61eull, 0x23b20df8014748c4ull, 0x196b89a7bb6a7a7aull, 54, 40, 7},
    {"CalcOnFills", 1, 0, 0x9a35288fb4021477ull, 0x14650fb0739d0383ull, 0x23b20df8014748c4ull, 0x196b89a7bb6a7a7aull, 54, 0, 7},
    {"CloseOrders", 0, 1, 0x78aaa462904b9084ull, 0x64efea584d7b65dfull, 0x61426583c5cf1a23ull, 0x40f54aeb30a141e1ull, 48, 48, 16},
    {"CloseOrders", 0, 0, 0x78aaa462904b9084ull, 0x14650fb0739d0383ull, 0x61426583c5cf1a23ull, 0x40f54aeb30a141e1ull, 48, 0, 16},
    {"CloseOrders", 1, 1, 0xefefcc57f3ef40c3ull, 0x84d84705062b33b6ull, 0x61426583c5cf1a23ull, 0x75645bbfc2692bf5ull, 48, 48, 16},
    {"CloseOrders", 1, 0, 0xefefcc57f3ef40c3ull, 0x14650fb0739d0383ull, 0x61426583c5cf1a23ull, 0x75645bbfc2692bf5ull, 48, 0, 16},
    {"CloseOrdersSlipped", 0, 1, 0x5ff503ed52dfbf13ull, 0xe2a145cac164f76dull, 0x0f201395d3fe211full, 0x34cc32f1aee0c5beull, 36, 36, 2},
    {"CloseOrdersSlipped", 0, 0, 0x5ff503ed52dfbf13ull, 0x14650fb0739d0383ull, 0x0f201395d3fe211full, 0x34cc32f1aee0c5beull, 36, 0, 2},
    {"CloseOrdersSlipped", 1, 1, 0x3e48204911233305ull, 0x63e2fcb94b01865eull, 0x0f201395d3fe211full, 0x15d8cc9940c6aa2bull, 36, 36, 2},
    {"CloseOrdersSlipped", 1, 0, 0x3e48204911233305ull, 0x14650fb0739d0383ull, 0x0f201395d3fe211full, 0x15d8cc9940c6aa2bull, 36, 0, 2},
    {"IntradayLoss", 0, 1, 0xb6689090f39b0131ull, 0xce8efebb9b0ac67dull, 0x60c9f061d60a69edull, 0x4926264d4457e70cull, 40, 40, 1},
    {"IntradayLoss", 0, 0, 0xb6689090f39b0131ull, 0x14650fb0739d0383ull, 0x60c9f061d60a69edull, 0x4926264d4457e70cull, 40, 0, 1},
    {"IntradayLoss", 1, 1, 0x44f46a11c56ae47dull, 0x43a163159573a05eull, 0x60c9f061d60a69edull, 0x2facc260081a4b97ull, 40, 40, 1},
    {"IntradayLoss", 1, 0, 0x44f46a11c56ae47dull, 0x14650fb0739d0383ull, 0x60c9f061d60a69edull, 0x2facc260081a4b97ull, 40, 0, 1},
    {"IntradayCapDeferred", 0, 1, 0xb68fa3295088faa5ull, 0x983f19d861eb5693ull, 0x2fa61401cccb3845ull, 0x2a7ea52c9e31d728ull, 24, 24, 1},
    {"IntradayCapDeferred", 0, 0, 0xb68fa3295088faa5ull, 0x14650fb0739d0383ull, 0x2fa61401cccb3845ull, 0x2a7ea52c9e31d728ull, 24, 0, 1},
    {"IntradayCapDeferred", 1, 1, 0x8fbc462d9dec28b0ull, 0x2d7aeee550294325ull, 0x6517fe8ea7437b74ull, 0x83e3b05d389aca2bull, 24, 24, 1},
    {"IntradayCapDeferred", 1, 0, 0x8fbc462d9dec28b0ull, 0x14650fb0739d0383ull, 0x6517fe8ea7437b74ull, 0x83e3b05d389aca2bull, 24, 0, 1},
    {"PreopenSlice", 0, 1, 0x18e1294e0251d009ull, 0x9a508f074555e81dull, 0x96bb4615ab0ad33bull, 0x71ad6ff0ca88e7abull, 36, 36, 1},
    {"PreopenSlice", 0, 0, 0x18e1294e0251d009ull, 0x14650fb0739d0383ull, 0x96bb4615ab0ad33bull, 0x71ad6ff0ca88e7abull, 36, 0, 1},
    {"PreopenSlice", 1, 1, 0xae46811cc805f2feull, 0xfd776edd8f5d54fdull, 0x96bb4615ab0ad33bull, 0x3d763b5254119d55ull, 36, 36, 1},
    {"PreopenSlice", 1, 0, 0xae46811cc805f2feull, 0x14650fb0739d0383ull, 0x96bb4615ab0ad33bull, 0x3d763b5254119d55ull, 36, 0, 1},
    {"SameBarBatch", 0, 1, 0x476093bc8f1452ddull, 0x044a0acbc2567613ull, 0x4da4b51a25292705ull, 0xa296a75984539d84ull, 36, 36, 12},
    {"SameBarBatch", 0, 0, 0x476093bc8f1452ddull, 0x14650fb0739d0383ull, 0x4da4b51a25292705ull, 0xa296a75984539d84ull, 36, 0, 12},
    {"SameBarBatch", 1, 1, 0xc10a05e32259302aull, 0x291bc44f8a832f0aull, 0x4da4b51a25292705ull, 0x4f00fe89531852a9ull, 36, 36, 12},
    {"SameBarBatch", 1, 0, 0xc10a05e32259302aull, 0x14650fb0739d0383ull, 0x4da4b51a25292705ull, 0x4f00fe89531852a9ull, 36, 0, 12},
    {"CommissionedShort", 0, 1, 0x0e032cad5e4d67acull, 0xbddf9ef4ee73e7cbull, 0x35b634c9ced2d3caull, 0x15b5dd82ab03c701ull, 32, 32, 1},
    {"CommissionedShort", 0, 0, 0x0e032cad5e4d67acull, 0x14650fb0739d0383ull, 0x35b634c9ced2d3caull, 0x15b5dd82ab03c701ull, 32, 0, 1},
    {"CommissionedShort", 1, 1, 0x2658be7b577483ebull, 0x8974f4cfbbbd8606ull, 0x35b634c9ced2d3caull, 0xf031fdd5c680447cull, 32, 32, 1},
    {"CommissionedShort", 1, 0, 0x2658be7b577483ebull, 0x14650fb0739d0383ull, 0x35b634c9ced2d3caull, 0xf031fdd5c680447cull, 32, 0, 1},
    {"AccountFx", 0, 1, 0xa8df3ef884fd565eull, 0x6f487ae9a9d303b5ull, 0x6fad55c92ec2de28ull, 0x41abff67514016feull, 48, 48, 1},
    {"AccountFx", 0, 0, 0xa8df3ef884fd565eull, 0x14650fb0739d0383ull, 0x6fad55c92ec2de28ull, 0x41abff67514016feull, 48, 0, 1},
    {"Stream", 0, 1, 0x15c03e1d8698ab4dull, 0x444d743d91adcbc3ull, 0xbe44c66b6a388e22ull, 0x95caf29ffd6a26b2ull, 40, 40, 5},
    {"Stream", 0, 0, 0x15c03e1d8698ab4dull, 0x14650fb0739d0383ull, 0xbe44c66b6a388e22ull, 0x95caf29ffd6a26b2ull, 40, 0, 5},
    {"Random01", 0, 1, 0x3351bf587479bddeull, 0xfc1dc92f053b803eull, 0xe6d673a2f0d40429ull, 0x9a9eea1462b68795ull, 55, 55, 15},
    {"Random01", 0, 0, 0x3351bf587479bddeull, 0x14650fb0739d0383ull, 0xe6d673a2f0d40429ull, 0x9a9eea1462b68795ull, 55, 0, 15},
    {"Random01", 1, 1, 0x87015d30b1495274ull, 0xff717362cb64f33aull, 0x8b2f1d5ce5ba6fb9ull, 0x940c1a86d9a9e757ull, 55, 55, 15},
    {"Random01", 1, 0, 0x87015d30b1495274ull, 0x14650fb0739d0383ull, 0x8b2f1d5ce5ba6fb9ull, 0x940c1a86d9a9e757ull, 55, 0, 15},
    {"Random02", 0, 1, 0xa63d9e3b7e9c8095ull, 0x6fe2a2f9509157d2ull, 0x6bea7daf4c5d3ee0ull, 0xf7f5adee091af27bull, 58, 40, 12},
    {"Random02", 0, 0, 0xa63d9e3b7e9c8095ull, 0x14650fb0739d0383ull, 0x6bea7daf4c5d3ee0ull, 0xf7f5adee091af27bull, 58, 0, 12},
    {"Random02", 1, 1, 0xfaf577deba78e558ull, 0x21cb1ccc458ac9c7ull, 0x415e15ff5812aebdull, 0xdd6cc5e8bb532495ull, 58, 40, 12},
    {"Random02", 1, 0, 0xfaf577deba78e558ull, 0x14650fb0739d0383ull, 0x415e15ff5812aebdull, 0xdd6cc5e8bb532495ull, 58, 0, 12},
    {"Random03", 0, 1, 0xf2148f83bd9fcb60ull, 0xd08141737ab06710ull, 0x6ed2b968ae7e07fcull, 0x4c70b716220eafe9ull, 44, 44, 12},
    {"Random03", 0, 0, 0xf2148f83bd9fcb60ull, 0x14650fb0739d0383ull, 0x6ed2b968ae7e07fcull, 0x4c70b716220eafe9ull, 44, 0, 12},
    {"Random03", 1, 1, 0x5b5b175f8bcee7a5ull, 0x0bce6985815c3de7ull, 0x6ed2b968ae7e07fcull, 0x5b962d2e02b61401ull, 44, 44, 12},
    {"Random03", 1, 0, 0x5b5b175f8bcee7a5ull, 0x14650fb0739d0383ull, 0x6ed2b968ae7e07fcull, 0x5b962d2e02b61401ull, 44, 0, 12},
    {"Random04", 0, 1, 0x657ee8ca4e6fbc3cull, 0x6bc630ea12f640e3ull, 0xcc6cf8406a1f71a0ull, 0xf8cb7492b78dc2b3ull, 44, 44, 15},
    {"Random04", 0, 0, 0x657ee8ca4e6fbc3cull, 0x14650fb0739d0383ull, 0xcc6cf8406a1f71a0ull, 0xf8cb7492b78dc2b3ull, 44, 0, 15},
    {"Random04", 1, 1, 0x5fee40eb5ff754e2ull, 0x7cbaca8c089c9ffcull, 0x3659e955e5220f85ull, 0x77460d45afab9654ull, 44, 44, 15},
    {"Random04", 1, 0, 0x5fee40eb5ff754e2ull, 0x14650fb0739d0383ull, 0x3659e955e5220f85ull, 0x77460d45afab9654ull, 44, 0, 15},
    {"Random05", 0, 1, 0x84a92f9016c358c2ull, 0x2869d4cdfa16a545ull, 0xf91857e72781f5aeull, 0xa355583534a35c70ull, 58, 53, 3},
    {"Random05", 0, 0, 0x84a92f9016c358c2ull, 0x14650fb0739d0383ull, 0xf91857e72781f5aeull, 0xa355583534a35c70ull, 58, 0, 3},
    {"Random05", 1, 1, 0x173032c37693311aull, 0x891b20cace81888eull, 0xf91857e72781f5aeull, 0x1fec485e18f9c998ull, 58, 53, 3},
    {"Random05", 1, 0, 0x173032c37693311aull, 0x14650fb0739d0383ull, 0xf91857e72781f5aeull, 0x1fec485e18f9c998ull, 58, 0, 3},
    {"Random06", 0, 1, 0xff16839a8c9096e1ull, 0x6dcb155d56f322f4ull, 0x0cbdce8837125d8dull, 0xc6967d346508273cull, 46, 46, 19},
    {"Random06", 0, 0, 0xff16839a8c9096e1ull, 0x14650fb0739d0383ull, 0x0cbdce8837125d8dull, 0xc6967d346508273cull, 46, 0, 19},
    {"Random06", 1, 1, 0x0d118406a4c4a074ull, 0x725ee1540114c151ull, 0xeff9238ba5d814a5ull, 0xbabd4cec2480d3d1ull, 46, 46, 19},
    {"Random06", 1, 0, 0x0d118406a4c4a074ull, 0x14650fb0739d0383ull, 0xeff9238ba5d814a5ull, 0xbabd4cec2480d3d1ull, 46, 0, 19},
    {"Random07", 0, 1, 0xfad0410d036c34cbull, 0x9d70e04754bc4a67ull, 0x67ce7c56c16f12a7ull, 0x84c8379215e85b25ull, 46, 46, 12},
    {"Random07", 0, 0, 0xfad0410d036c34cbull, 0x14650fb0739d0383ull, 0x67ce7c56c16f12a7ull, 0x84c8379215e85b25ull, 46, 0, 12},
    {"Random07", 1, 1, 0x47fa28f789098e4cull, 0xf8d5c47c8acd83bfull, 0x67ce7c56c16f12a7ull, 0x627325bb78d1393aull, 46, 46, 12},
    {"Random07", 1, 0, 0x47fa28f789098e4cull, 0x14650fb0739d0383ull, 0x67ce7c56c16f12a7ull, 0x627325bb78d1393aull, 46, 0, 12},
    {"Random08", 0, 1, 0x006555220dd93a3cull, 0x4a320d63fc863446ull, 0x7c499aef8779f27full, 0xf19ca29abdb8df52ull, 89, 59, 22},
    {"Random08", 0, 0, 0x006555220dd93a3cull, 0x14650fb0739d0383ull, 0x7c499aef8779f27full, 0xf19ca29abdb8df52ull, 89, 0, 22},
    {"Random08", 1, 1, 0x84d398074bf09598ull, 0x9380a516db2cb82aull, 0x6c38848f492c8992ull, 0xa1a14844d3ac5451ull, 90, 59, 22},
    {"Random08", 1, 0, 0x84d398074bf09598ull, 0x14650fb0739d0383ull, 0x6c38848f492c8992ull, 0xa1a14844d3ac5451ull, 90, 0, 22},
    {"Random09", 0, 1, 0xdf3032e35723efc7ull, 0x732ed63352a529b9ull, 0xcda6a598aa82b5f0ull, 0xf19a876f1500dc15ull, 58, 58, 2},
    {"Random09", 0, 0, 0xdf3032e35723efc7ull, 0x14650fb0739d0383ull, 0xcda6a598aa82b5f0ull, 0xf19a876f1500dc15ull, 58, 0, 2},
    {"Random09", 1, 1, 0x17b44f1f27a0ad96ull, 0xdabd3b831cc5362bull, 0xcda6a598aa82b5f0ull, 0x3bf95a79523f3fbaull, 58, 58, 2},
    {"Random09", 1, 0, 0x17b44f1f27a0ad96ull, 0x14650fb0739d0383ull, 0xcda6a598aa82b5f0ull, 0x3bf95a79523f3fbaull, 58, 0, 2},
    {"Random10", 0, 1, 0x4e2afe522da4dbdcull, 0x24af40a34378cae0ull, 0x4bf91f9abde25f6eull, 0x839b48d02ced817aull, 62, 51, 21},
    {"Random10", 0, 0, 0x4e2afe522da4dbdcull, 0x14650fb0739d0383ull, 0x4bf91f9abde25f6eull, 0x839b48d02ced817aull, 62, 0, 21},
    {"Random10", 1, 1, 0x4def2d25eabd2337ull, 0xee439ca8e81098fcull, 0xe072465c0bda70cbull, 0xe1e99b44b6f698f0ull, 62, 51, 21},
    {"Random10", 1, 0, 0x4def2d25eabd2337ull, 0x14650fb0739d0383ull, 0xe072465c0bda70cbull, 0xe1e99b44b6f698f0ull, 62, 0, 21},
    {"Random11", 0, 1, 0x75ee3e0fafbf3de1ull, 0xbb552fe15ab842efull, 0x2f92b1af8d2cfafcull, 0xfb8b48846fe0e318ull, 60, 60, 3},
    {"Random11", 0, 0, 0x75ee3e0fafbf3de1ull, 0x14650fb0739d0383ull, 0x2f92b1af8d2cfafcull, 0xfb8b48846fe0e318ull, 60, 0, 3},
    {"Random11", 1, 1, 0xcacee054a7d897e5ull, 0x93337c31cc188134ull, 0x2f92b1af8d2cfafcull, 0xba15733c6a5a459eull, 60, 60, 3},
    {"Random11", 1, 0, 0xcacee054a7d897e5ull, 0x14650fb0739d0383ull, 0x2f92b1af8d2cfafcull, 0xba15733c6a5a459eull, 60, 0, 3},
    {"Random12", 0, 1, 0x96de7987ec6fc420ull, 0x0d4460a14603d7b8ull, 0x221d65df1a72e35eull, 0x579c327f643b35a9ull, 94, 62, 23},
    {"Random12", 0, 0, 0x96de7987ec6fc420ull, 0x14650fb0739d0383ull, 0x221d65df1a72e35eull, 0x579c327f643b35a9ull, 94, 0, 23},
    {"Random12", 1, 1, 0xeeef8b3792a32142ull, 0x550e35d5b89de601ull, 0xb1c5070ce6574a06ull, 0x28a5e5fd31eb12b3ull, 94, 62, 23},
    {"Random12", 1, 0, 0xeeef8b3792a32142ull, 0x14650fb0739d0383ull, 0xb1c5070ce6574a06ull, 0x28a5e5fd31eb12b3ull, 94, 0, 23},
    {"Random13", 0, 1, 0x066daafa35213649ull, 0xd93380a107ba832full, 0xcdf7b5ce1f4314d9ull, 0x862e892e3b95bbbbull, 60, 60, 16},
    {"Random13", 0, 0, 0x066daafa35213649ull, 0x14650fb0739d0383ull, 0xcdf7b5ce1f4314d9ull, 0x862e892e3b95bbbbull, 60, 0, 16},
    {"Random13", 1, 1, 0x6841e420eef8fc2cull, 0xa7905281fb06836eull, 0x3c2889e87e788069ull, 0xe6b20ad8d23ef70aull, 60, 60, 16},
    {"Random13", 1, 0, 0x6841e420eef8fc2cull, 0x14650fb0739d0383ull, 0x3c2889e87e788069ull, 0xe6b20ad8d23ef70aull, 60, 0, 16},
    {"Random14", 0, 1, 0x66aa2ba79e6cb75eull, 0x18fbf719d83a687cull, 0x4e8d14373274d558ull, 0x3549fea3718d3616ull, 49, 49, 16},
    {"Random14", 0, 0, 0x66aa2ba79e6cb75eull, 0x14650fb0739d0383ull, 0x4e8d14373274d558ull, 0x3549fea3718d3616ull, 49, 0, 16},
    {"Random14", 1, 1, 0x0eac72a8a3363bf2ull, 0x0b52936e6690f163ull, 0x4e8d14373274d558ull, 0x0495bbae81b60fc7ull, 49, 49, 16},
    {"Random14", 1, 0, 0x0eac72a8a3363bf2ull, 0x14650fb0739d0383ull, 0x4e8d14373274d558ull, 0x0495bbae81b60fc7ull, 49, 0, 16},
    {"Random15", 0, 1, 0x4214fbd6bd2653cfull, 0xc2d99f2b7a58677aull, 0xdded228a32e2a9e0ull, 0xe9bd419b7c436c5bull, 42, 42, 10},
    {"Random15", 0, 0, 0x4214fbd6bd2653cfull, 0x14650fb0739d0383ull, 0xdded228a32e2a9e0ull, 0xe9bd419b7c436c5bull, 42, 0, 10},
    {"Random15", 1, 1, 0x34be9254e4e07416ull, 0x037d699ba4e4cdf5ull, 0xb413a1f1b1d106fcull, 0xc90b5d8388477acaull, 42, 42, 10},
    {"Random15", 1, 0, 0x34be9254e4e07416ull, 0x14650fb0739d0383ull, 0xb413a1f1b1d106fcull, 0xc90b5d8388477acaull, 42, 0, 10},
    {"Random16", 0, 1, 0x7e9342d7b48832aeull, 0xee5f028901e529daull, 0x894ec2a3cafc14c8ull, 0x1b1481f468eb9ce4ull, 54, 54, 14},
    {"Random16", 0, 0, 0x7e9342d7b48832aeull, 0x14650fb0739d0383ull, 0x894ec2a3cafc14c8ull, 0x1b1481f468eb9ce4ull, 54, 0, 14},
    {"Random16", 1, 1, 0xb717cda27bbdf9f7ull, 0x2359715d265c61eaull, 0x06ed58db389781aaull, 0x9e5c4f9c78078f7dull, 54, 54, 14},
    {"Random16", 1, 0, 0xb717cda27bbdf9f7ull, 0x14650fb0739d0383ull, 0x06ed58db389781aaull, 0x9e5c4f9c78078f7dull, 54, 0, 14},
    {"Random17", 0, 1, 0xfef12d40b18d4d8cull, 0x1483bac36e89b306ull, 0xe74646e9146ec0dbull, 0xe1be378abc7a0f5aull, 51, 47, 3},
    {"Random17", 0, 0, 0xfef12d40b18d4d8cull, 0x14650fb0739d0383ull, 0xe74646e9146ec0dbull, 0xe1be378abc7a0f5aull, 51, 0, 3},
    {"Random17", 1, 1, 0xc68a18e04dcb7ee9ull, 0x4f284dc82a958be4ull, 0xf3e62779123d7565ull, 0x878839dae216fabfull, 49, 47, 1},
    {"Random17", 1, 0, 0xc68a18e04dcb7ee9ull, 0x14650fb0739d0383ull, 0xf3e62779123d7565ull, 0x878839dae216fabfull, 49, 0, 1},
    {"Random18", 0, 1, 0xd32bd1140414b87aull, 0xea8ebccee1a364f5ull, 0xd8b1ce3cab1f5711ull, 0xc9426ce38e734d02ull, 75, 62, 9},
    {"Random18", 0, 0, 0xd32bd1140414b87aull, 0x14650fb0739d0383ull, 0xd8b1ce3cab1f5711ull, 0xc9426ce38e734d02ull, 75, 0, 9},
    {"Random18", 1, 1, 0xe2bac7847e362547ull, 0xcc7c34aa011a1d0dull, 0x5f03c99e6854a46aull, 0x2db348818bf4f4c0ull, 66, 62, 3},
    {"Random18", 1, 0, 0xe2bac7847e362547ull, 0x14650fb0739d0383ull, 0x5f03c99e6854a46aull, 0x2db348818bf4f4c0ull, 66, 0, 3},
    {"Random19", 0, 1, 0xfe3a0e9f9ec52213ull, 0xb2674f253f46eefeull, 0x0713a3bde745d7edull, 0x9689a04bd8135453ull, 40, 40, 11},
    {"Random19", 0, 0, 0xfe3a0e9f9ec52213ull, 0x14650fb0739d0383ull, 0x0713a3bde745d7edull, 0x9689a04bd8135453ull, 40, 0, 11},
    {"Random19", 1, 1, 0x347c46e56e92d14aull, 0x5e3dfd16f59ffb25ull, 0x64b2d741e37ee3e1ull, 0x2e7ffdb824a9b505ull, 40, 40, 12},
    {"Random19", 1, 0, 0x347c46e56e92d14aull, 0x14650fb0739d0383ull, 0x64b2d741e37ee3e1ull, 0x2e7ffdb824a9b505ull, 40, 0, 12},
    {"Random20", 0, 1, 0xc2858d37ab4d6a1cull, 0xce88fdae76304870ull, 0x0edb91440d1ab0ffull, 0x49579214d92fd4e8ull, 65, 57, 21},
    {"Random20", 0, 0, 0xc2858d37ab4d6a1cull, 0x14650fb0739d0383ull, 0x0edb91440d1ab0ffull, 0x49579214d92fd4e8ull, 65, 0, 21},
    {"Random20", 1, 1, 0xd80140b42036818bull, 0x9b78830dc20afdbbull, 0x17a4e44afc47f30aull, 0x0fd8e793b827d326ull, 67, 57, 21},
    {"Random20", 1, 0, 0xd80140b42036818bull, 0x14650fb0739d0383ull, 0x17a4e44afc47f30aull, 0x0fd8e793b827d326ull, 67, 0, 21},
    {"Random21", 0, 1, 0x9f720f55ebaee588ull, 0xcd8bf2d89e24434bull, 0x9c406391ac26ce52ull, 0xf52bd2e1c5bc2855ull, 54, 54, 18},
    {"Random21", 0, 0, 0x9f720f55ebaee588ull, 0x14650fb0739d0383ull, 0x9c406391ac26ce52ull, 0xf52bd2e1c5bc2855ull, 54, 0, 18},
    {"Random21", 1, 1, 0x5c92c4b4fd007e6eull, 0xc89db4e14732da6cull, 0x5d8743ec5b90eb5full, 0x632796475ab783d9ull, 54, 54, 18},
    {"Random21", 1, 0, 0x5c92c4b4fd007e6eull, 0x14650fb0739d0383ull, 0x5d8743ec5b90eb5full, 0x632796475ab783d9ull, 54, 0, 18},
    {"Random22", 0, 1, 0x34586faa06be4d4eull, 0x1851f84d839bb17dull, 0xc1df4360bc4a3fefull, 0xbee1acfbfa21e455ull, 68, 49, 13},
    {"Random22", 0, 0, 0x34586faa06be4d4eull, 0x14650fb0739d0383ull, 0xc1df4360bc4a3fefull, 0xbee1acfbfa21e455ull, 68, 0, 13},
    {"Random22", 1, 1, 0x402760c13edc4530ull, 0x706d6e72e11fc17dull, 0x10a96e2390fa0534ull, 0x552113da7e511b11ull, 68, 49, 13},
    {"Random22", 1, 0, 0x402760c13edc4530ull, 0x14650fb0739d0383ull, 0x10a96e2390fa0534ull, 0x552113da7e511b11ull, 68, 0, 13},
    {"Random23", 0, 1, 0xdffd3457001e7232ull, 0x55c186e94482b1baull, 0xf0e62f804df9e022ull, 0x8460940c29edf892ull, 56, 54, 1},
    {"Random23", 0, 0, 0xdffd3457001e7232ull, 0x14650fb0739d0383ull, 0xf0e62f804df9e022ull, 0x8460940c29edf892ull, 56, 0, 1},
    {"Random23", 1, 1, 0x1b30ae79935f388aull, 0x776ee2097abe910full, 0xf0e62f804df9e022ull, 0x6ad68c37e42fab8dull, 56, 54, 1},
    {"Random23", 1, 0, 0x1b30ae79935f388aull, 0x14650fb0739d0383ull, 0xf0e62f804df9e022ull, 0x6ad68c37e42fab8dull, 56, 0, 1},
    {"Random24", 0, 1, 0xa3ef1752d7b68e50ull, 0x0c57cb7599a0a28dull, 0x9bf1bccf565c47f4ull, 0xa26cf7970e8a4472ull, 60, 60, 16},
    {"Random24", 0, 0, 0xa3ef1752d7b68e50ull, 0x14650fb0739d0383ull, 0x9bf1bccf565c47f4ull, 0xa26cf7970e8a4472ull, 60, 0, 16},
    {"Random24", 1, 1, 0xebe4159af9517ba1ull, 0xb96e61bb4e216553ull, 0xcdafd09a1c076093ull, 0xee89326a881da5d6ull, 60, 60, 16},
    {"Random24", 1, 0, 0xebe4159af9517ba1ull, 0x14650fb0739d0383ull, 0xcdafd09a1c076093ull, 0xee89326a881da5d6ull, 60, 0, 16},
    {"Random25", 0, 1, 0x0ea6c746942a08e5ull, 0x8af8be49cf9d1483ull, 0x0f04fd051ade0867ull, 0x4698f9acfbcabfc1ull, 44, 44, 9},
    {"Random25", 0, 0, 0x0ea6c746942a08e5ull, 0x14650fb0739d0383ull, 0x0f04fd051ade0867ull, 0x4698f9acfbcabfc1ull, 44, 0, 9},
    {"Random25", 1, 1, 0x5372bc48e086b0adull, 0x8f272bfb014c464eull, 0xc898dcb54fde7de0ull, 0x9e4d46e095f760eeull, 44, 44, 9},
    {"Random25", 1, 0, 0x5372bc48e086b0adull, 0x14650fb0739d0383ull, 0xc898dcb54fde7de0ull, 0x9e4d46e095f760eeull, 44, 0, 9},
    {"Random26", 0, 1, 0x455ad2a05bff623eull, 0x0a4ff5cd60542017ull, 0x8c7da6d2877ba4b9ull, 0xd84308efd5416c83ull, 42, 42, 11},
    {"Random26", 0, 0, 0x455ad2a05bff623eull, 0x14650fb0739d0383ull, 0x8c7da6d2877ba4b9ull, 0xd84308efd5416c83ull, 42, 0, 11},
    {"Random26", 1, 1, 0x8164c41b729bd8e9ull, 0x03fe20a00dabaf87ull, 0x38c84d9283ec2055ull, 0x243017b7662290efull, 42, 42, 12},
    {"Random26", 1, 0, 0x8164c41b729bd8e9ull, 0x14650fb0739d0383ull, 0x38c84d9283ec2055ull, 0x243017b7662290efull, 42, 0, 12},
    {"Random27", 0, 1, 0x7db743b5c17b147cull, 0x347dbbe72f563d7dull, 0x52ab6af8447acd3bull, 0xd48ae4be74fd8b90ull, 50, 50, 22},
    {"Random27", 0, 0, 0x7db743b5c17b147cull, 0x14650fb0739d0383ull, 0x52ab6af8447acd3bull, 0xd48ae4be74fd8b90ull, 50, 0, 22},
    {"Random27", 1, 1, 0xf03c0ad1289be2aaull, 0xde8308df59a1fbf9ull, 0x52ab6af8447acd3bull, 0x2803bfeb9b20cf6aull, 50, 50, 22},
    {"Random27", 1, 0, 0xf03c0ad1289be2aaull, 0x14650fb0739d0383ull, 0x52ab6af8447acd3bull, 0x2803bfeb9b20cf6aull, 50, 0, 22},
    {"Random28", 0, 1, 0x1e2d6929b835e55full, 0x987eaf5d02594519ull, 0x7956544feccdd39bull, 0x55b5054f37d714b9ull, 54, 54, 19},
    {"Random28", 0, 0, 0x1e2d6929b835e55full, 0x14650fb0739d0383ull, 0x7956544feccdd39bull, 0x55b5054f37d714b9ull, 54, 0, 19},
    {"Random28", 1, 1, 0x4ef4588f633254efull, 0x3ef305fd4fc55ea8ull, 0x4951a126adc25fb5ull, 0x9d4b0c9798f1d2d0ull, 54, 54, 19},
    {"Random28", 1, 0, 0x4ef4588f633254efull, 0x14650fb0739d0383ull, 0x4951a126adc25fb5ull, 0x9d4b0c9798f1d2d0ull, 54, 0, 19},
    {"Random29", 0, 1, 0x4afcfebea18fcc91ull, 0x06098b694ff1cfd5ull, 0xe6aec4ce1ae7ccd1ull, 0x60491047ea0f18c0ull, 57, 57, 1},
    {"Random29", 0, 0, 0x4afcfebea18fcc91ull, 0x14650fb0739d0383ull, 0xe6aec4ce1ae7ccd1ull, 0x60491047ea0f18c0ull, 57, 0, 1},
    {"Random29", 1, 1, 0x7215baa04461a0ccull, 0xe1dc8fcc25403cf4ull, 0xe6aec4ce1ae7ccd1ull, 0x925ae447839ec905ull, 57, 57, 1},
    {"Random29", 1, 0, 0x7215baa04461a0ccull, 0x14650fb0739d0383ull, 0xe6aec4ce1ae7ccd1ull, 0x925ae447839ec905ull, 57, 0, 1},
    {"Random30", 0, 1, 0xa3272423c2c23216ull, 0xcfb548156e8490aaull, 0x260809f2d3657490ull, 0xfd9737a7c873464bull, 61, 61, 1},
    {"Random30", 0, 0, 0xa3272423c2c23216ull, 0x14650fb0739d0383ull, 0x260809f2d3657490ull, 0xfd9737a7c873464bull, 61, 0, 1},
    {"Random30", 1, 1, 0x947cd2a4933013f2ull, 0x0221982a215bf5ecull, 0x260809f2d3657490ull, 0x89d80113ffa2163full, 61, 61, 1},
    {"Random30", 1, 0, 0x947cd2a4933013f2ull, 0x14650fb0739d0383ull, 0x260809f2d3657490ull, 0x89d80113ffa2163full, 61, 0, 1},
    {"Random31", 0, 1, 0xdabebcf36177bb3aull, 0xfe4b8f6f64a39dfbull, 0xd062b7004cbbebfcull, 0x24d62cf03819ace9ull, 49, 49, 7},
    {"Random31", 0, 0, 0xdabebcf36177bb3aull, 0x14650fb0739d0383ull, 0xd062b7004cbbebfcull, 0x24d62cf03819ace9ull, 49, 0, 7},
    {"Random31", 1, 1, 0x7436e22297dc1905ull, 0xc777a55f33fd1ff7ull, 0xb65d332cf18d9422ull, 0xa0418ebe116d2d18ull, 49, 49, 7},
    {"Random31", 1, 0, 0x7436e22297dc1905ull, 0x14650fb0739d0383ull, 0xb65d332cf18d9422ull, 0xa0418ebe116d2d18ull, 49, 0, 7},
    {"Random32", 0, 1, 0x6e76c9b2a7e44ba8ull, 0x653896172e523d5eull, 0x7ba8168197042fd2ull, 0x4767bf0d7c6239f0ull, 62, 62, 17},
    {"Random32", 0, 0, 0x6e76c9b2a7e44ba8ull, 0x14650fb0739d0383ull, 0x7ba8168197042fd2ull, 0x4767bf0d7c6239f0ull, 62, 0, 17},
    {"Random32", 1, 1, 0xc9fa8f6a8e48860eull, 0x8a1996cc13199c66ull, 0xd926664b89cf0693ull, 0x497d13f7fadcc3f1ull, 62, 62, 17},
    {"Random32", 1, 0, 0xc9fa8f6a8e48860eull, 0x14650fb0739d0383ull, 0xd926664b89cf0693ull, 0x497d13f7fadcc3f1ull, 62, 0, 17},
    {"Random33", 0, 1, 0xbcd6ab789d67e659ull, 0x45718116fab79001ull, 0xa9ba7eec074f6f6eull, 0xca98892046f2558eull, 51, 51, 12},
    {"Random33", 0, 0, 0xbcd6ab789d67e659ull, 0x14650fb0739d0383ull, 0xa9ba7eec074f6f6eull, 0xca98892046f2558eull, 51, 0, 12},
    {"Random33", 1, 1, 0x4cb6adf9ea13b627ull, 0xc9b414968e3131f0ull, 0xb4d21ef0c281abcaull, 0x3bc7f5d144f25611ull, 51, 51, 12},
    {"Random33", 1, 0, 0x4cb6adf9ea13b627ull, 0x14650fb0739d0383ull, 0xb4d21ef0c281abcaull, 0x3bc7f5d144f25611ull, 51, 0, 12},
    {"Random34", 0, 1, 0x7319aa6b879f1239ull, 0xa67b2fc4bd74a4bcull, 0x0055f1963249e696ull, 0x84712b03f8772009ull, 51, 51, 1},
    {"Random34", 0, 0, 0x7319aa6b879f1239ull, 0x14650fb0739d0383ull, 0x0055f1963249e696ull, 0x84712b03f8772009ull, 51, 0, 1},
    {"Random34", 1, 1, 0x7a60ed5e300913eeull, 0xe13c5840924dd1a4ull, 0x81535eb933e496e7ull, 0x6ddc7de87e8ca91cull, 51, 51, 1},
    {"Random34", 1, 0, 0x7a60ed5e300913eeull, 0x14650fb0739d0383ull, 0x81535eb933e496e7ull, 0x6ddc7de87e8ca91cull, 51, 0, 1},
    {"Random35", 0, 1, 0x4e0aff11cd5f07a5ull, 0x0b90dbf913780be0ull, 0xc57a361b1b9363f7ull, 0x0c9d855875a26199ull, 63, 63, 20},
    {"Random35", 0, 0, 0x4e0aff11cd5f07a5ull, 0x14650fb0739d0383ull, 0xc57a361b1b9363f7ull, 0x0c9d855875a26199ull, 63, 0, 20},
    {"Random35", 1, 1, 0x65d649eee8fe6926ull, 0xe8a3ec1030b74020ull, 0x3b98dff7e400df60ull, 0xb593c1fb5a7f5bfeull, 63, 63, 22},
    {"Random35", 1, 0, 0x65d649eee8fe6926ull, 0x14650fb0739d0383ull, 0x3b98dff7e400df60ull, 0xb593c1fb5a7f5bfeull, 63, 0, 22},
    {"Random36", 0, 1, 0xf71288c29a82193dull, 0xac0f74d07ed5b7f3ull, 0x43a61dbcaddd37f7ull, 0x1a85c1321d30841eull, 86, 60, 20},
    {"Random36", 0, 0, 0xf71288c29a82193dull, 0x14650fb0739d0383ull, 0x43a61dbcaddd37f7ull, 0x1a85c1321d30841eull, 86, 0, 20},
    {"Random36", 1, 1, 0x0186f3be9fe16bd9ull, 0x674beeccfa5ae565ull, 0xf40259ffdcc3ce8cull, 0x0496153049302039ull, 86, 60, 20},
    {"Random36", 1, 0, 0x0186f3be9fe16bd9ull, 0x14650fb0739d0383ull, 0xf40259ffdcc3ce8cull, 0x0496153049302039ull, 86, 0, 20},
    {"Random37", 0, 1, 0xf916b20e172ab7e4ull, 0xf54478f71d1856c9ull, 0xaa2fe85cc2fa9210ull, 0xd0b0154237503b82ull, 65, 45, 14},
    {"Random37", 0, 0, 0xf916b20e172ab7e4ull, 0x14650fb0739d0383ull, 0xaa2fe85cc2fa9210ull, 0xd0b0154237503b82ull, 65, 0, 14},
    {"Random37", 1, 1, 0x5811e2c8542e043cull, 0xfde138c3d360a24eull, 0xf663d8652985f92aull, 0x2fcf78cd447b8851ull, 65, 45, 14},
    {"Random37", 1, 0, 0x5811e2c8542e043cull, 0x14650fb0739d0383ull, 0xf663d8652985f92aull, 0x2fcf78cd447b8851ull, 65, 0, 14},
    {"Random38", 0, 1, 0x3c4bc3ab5fa1e32full, 0x7d2fd2927705a894ull, 0x82cef38d4688f0b7ull, 0xad8893c2fadadbb9ull, 54, 54, 8},
    {"Random38", 0, 0, 0x3c4bc3ab5fa1e32full, 0x14650fb0739d0383ull, 0x82cef38d4688f0b7ull, 0xad8893c2fadadbb9ull, 54, 0, 8},
    {"Random38", 1, 1, 0xab0aa2b76927d1bbull, 0xc26c521cfe38f53dull, 0x82cef38d4688f0b7ull, 0x98565427c460c593ull, 54, 54, 8},
    {"Random38", 1, 0, 0xab0aa2b76927d1bbull, 0x14650fb0739d0383ull, 0x82cef38d4688f0b7ull, 0x98565427c460c593ull, 54, 0, 8},
    {"Random39", 0, 1, 0xbbd09983a4448555ull, 0x3c228ca3405e6786ull, 0xc193386eb35a8e65ull, 0x0ffe2b08d5ee6493ull, 44, 44, 19},
    {"Random39", 0, 0, 0xbbd09983a4448555ull, 0x14650fb0739d0383ull, 0xc193386eb35a8e65ull, 0x0ffe2b08d5ee6493ull, 44, 0, 19},
    {"Random39", 1, 1, 0x2d0b1aeea1ea6e41ull, 0x769918035ea10836ull, 0x5d7e93c6c5619486ull, 0x143b7be6ae59a96bull, 44, 44, 19},
    {"Random39", 1, 0, 0x2d0b1aeea1ea6e41ull, 0x14650fb0739d0383ull, 0x5d7e93c6c5619486ull, 0x143b7be6ae59a96bull, 44, 0, 19},
    {"Random40", 0, 1, 0xf1b3cd38943fa1bbull, 0x9cb49f8be932c938ull, 0xff5b98d9a9e2f729ull, 0xd64219df0888183dull, 79, 53, 18},
    {"Random40", 0, 0, 0xf1b3cd38943fa1bbull, 0x14650fb0739d0383ull, 0xff5b98d9a9e2f729ull, 0xd64219df0888183dull, 79, 0, 18},
    {"Random40", 1, 1, 0x25f484923ea40f74ull, 0xaba3201e37293b4full, 0x076dbb882284bf79ull, 0x3ec754b3fa1a9631ull, 79, 53, 19},
    {"Random40", 1, 0, 0x25f484923ea40f74ull, 0x14650fb0739d0383ull, 0x076dbb882284bf79ull, 0x3ec754b3fa1a9631ull, 79, 0, 19},
    {"Random41", 0, 1, 0xf33ceae1e23eba36ull, 0x1d75928e277d6fc9ull, 0x9520c91295193892ull, 0x28a52635a0e03581ull, 49, 40, 5},
    {"Random41", 0, 0, 0xf33ceae1e23eba36ull, 0x14650fb0739d0383ull, 0x9520c91295193892ull, 0x28a52635a0e03581ull, 49, 0, 5},
    {"Random41", 1, 1, 0xa5333eed1cd6bcd0ull, 0x62438311337ae619ull, 0x9520c91295193892ull, 0x7bdedb76250a4fbdull, 49, 40, 5},
    {"Random41", 1, 0, 0xa5333eed1cd6bcd0ull, 0x14650fb0739d0383ull, 0x9520c91295193892ull, 0x7bdedb76250a4fbdull, 49, 0, 5},
    {"Random42", 0, 1, 0xd4a0e4b799f3c97bull, 0x1ca7eea15294d71bull, 0x49dee91019dc7ff1ull, 0x23a8e07b7181f490ull, 60, 60, 14},
    {"Random42", 0, 0, 0xd4a0e4b799f3c97bull, 0x14650fb0739d0383ull, 0x49dee91019dc7ff1ull, 0x23a8e07b7181f490ull, 60, 0, 14},
    {"Random42", 1, 1, 0x6544034f265fb43cull, 0x038d465511a413b1ull, 0xb35149b96c761c0bull, 0x7b4c607af3fc4f93ull, 60, 60, 14},
    {"Random42", 1, 0, 0x6544034f265fb43cull, 0x14650fb0739d0383ull, 0xb35149b96c761c0bull, 0x7b4c607af3fc4f93ull, 60, 0, 14},
    {"Random43", 0, 1, 0xf5109311aa219cd2ull, 0x60f1c8cd1a878da5ull, 0x8a290002ba9335b6ull, 0xd53363cb8cf7b38dull, 63, 63, 14},
    {"Random43", 0, 0, 0xf5109311aa219cd2ull, 0x14650fb0739d0383ull, 0x8a290002ba9335b6ull, 0xd53363cb8cf7b38dull, 63, 0, 14},
    {"Random43", 1, 1, 0xd8c9b27154cb3596ull, 0x0db1b7b1345be28cull, 0x43ec07e78bf13bc5ull, 0xf3ca44bf81150142ull, 63, 63, 14},
    {"Random43", 1, 0, 0xd8c9b27154cb3596ull, 0x14650fb0739d0383ull, 0x43ec07e78bf13bc5ull, 0xf3ca44bf81150142ull, 63, 0, 14},
    {"Random44", 0, 1, 0xe8a7a1f14d454a54ull, 0x4d6e3c4cf44e2f6full, 0x54da85b53b86d17cull, 0x292be4ddda9da1d5ull, 65, 47, 12},
    {"Random44", 0, 0, 0xe8a7a1f14d454a54ull, 0x14650fb0739d0383ull, 0x54da85b53b86d17cull, 0x292be4ddda9da1d5ull, 65, 0, 12},
    {"Random44", 1, 1, 0x6b4ad59b2e3a545dull, 0x8ca7ef1b83853fc1ull, 0xc04abaf4d79038d7ull, 0xae27b392bbadb123ull, 65, 47, 13},
    {"Random44", 1, 0, 0x6b4ad59b2e3a545dull, 0x14650fb0739d0383ull, 0xc04abaf4d79038d7ull, 0xae27b392bbadb123ull, 65, 0, 13},
    {"Random45", 0, 1, 0x05cde6791232595bull, 0xd10637ca4cbd8675ull, 0x65c27cc60b70a39bull, 0x41a5941d773bd5edull, 96, 63, 24},
    {"Random45", 0, 0, 0x05cde6791232595bull, 0x14650fb0739d0383ull, 0x65c27cc60b70a39bull, 0x41a5941d773bd5edull, 96, 0, 24},
    {"Random45", 1, 1, 0x71b88fe1c0ffd1d6ull, 0x7154e227f9a61fb0ull, 0xa69c6bb4ecdd85e9ull, 0x871e6418d30310ceull, 98, 63, 24},
    {"Random45", 1, 0, 0x71b88fe1c0ffd1d6ull, 0x14650fb0739d0383ull, 0xa69c6bb4ecdd85e9ull, 0x871e6418d30310ceull, 98, 0, 24},
    {"Random46", 0, 1, 0x151dd67055f2721bull, 0xdae3073d3ef42690ull, 0xfaba8060a07d20fdull, 0xdbe95ebc33d3bea3ull, 52, 52, 1},
    {"Random46", 0, 0, 0x151dd67055f2721bull, 0x14650fb0739d0383ull, 0xfaba8060a07d20fdull, 0xdbe95ebc33d3bea3ull, 52, 0, 1},
    {"Random46", 1, 1, 0xc7fabe3eff4e04abull, 0x2e8807d7e58ddbaeull, 0xfaba8060a07d20fdull, 0xc55b169b9fa2f641ull, 52, 52, 1},
    {"Random46", 1, 0, 0xc7fabe3eff4e04abull, 0x14650fb0739d0383ull, 0xfaba8060a07d20fdull, 0xc55b169b9fa2f641ull, 52, 0, 1},
    {"Random47", 0, 1, 0x7649e5a47fdc9609ull, 0x38467a7ac5c8e6e0ull, 0x522497c980811fd9ull, 0x52bdb5ed08464f44ull, 57, 57, 13},
    {"Random47", 0, 0, 0x7649e5a47fdc9609ull, 0x14650fb0739d0383ull, 0x522497c980811fd9ull, 0x52bdb5ed08464f44ull, 57, 0, 13},
    {"Random47", 1, 1, 0x7cc6d10faac81ecaull, 0xa780f8d6dd09820eull, 0x522497c980811fd9ull, 0x181522a1039ae3a5ull, 57, 57, 13},
    {"Random47", 1, 0, 0x7cc6d10faac81ecaull, 0x14650fb0739d0383ull, 0x522497c980811fd9ull, 0x181522a1039ae3a5ull, 57, 0, 13},
    {"Random48", 0, 1, 0x2e66c78fea970a6bull, 0x595fb354cd5f6b96ull, 0x935393ec134d3933ull, 0xa56085fff0f30811ull, 48, 48, 7},
    {"Random48", 0, 0, 0x2e66c78fea970a6bull, 0x14650fb0739d0383ull, 0x935393ec134d3933ull, 0xa56085fff0f30811ull, 48, 0, 7},
    {"Random48", 1, 1, 0x67eaabd1b8d3f214ull, 0x4651c5e2dfbaa107ull, 0x935393ec134d3933ull, 0xd544d2b879c589d5ull, 48, 48, 7},
    {"Random48", 1, 0, 0x67eaabd1b8d3f214ull, 0x14650fb0739d0383ull, 0x935393ec134d3933ull, 0xd544d2b879c589d5ull, 48, 0, 7},
};
