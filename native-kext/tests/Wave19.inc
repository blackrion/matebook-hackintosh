// SPDX-License-Identifier: MIT
static int archiveTest(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL create, BOOL live) {
    NSURL *url=[NSURL fileURLWithPath:NSProcessInfo.processInfo.environment[@"XE_ARCHIVE_PATH"]];
    MTLBinaryArchiveDescriptor *descriptor=[MTLBinaryArchiveDescriptor new];
    if (!create) descriptor.url=url;
    NSError *error=nil;
    uint64_t start=now();
    archive=[d newBinaryArchiveWithDescriptor:descriptor error:&error];
    CHECK(archive && archive.device==d && !error);
    printf("Archive open %llu ns\n",now()-start);
    if (!create) {
        CHECK(!compute(d,q,live));
        CHECK(!render(d,q,live,NO,NULL,0));
        CHECK(!constants(d,q,nil,live));
        CHECK(audit_passed(audit_loaded_images()));
        return 0;
    }
    id<MTLLibrary> fc=library(d,@"func_const"), tri=library(d,@"tri_render");
    NSArray *functions=@[[library(d,@"vec_add") newFunctionWithName:@"vec_add"],
                          variant(fc,@"specialize",NO),variant(fc,@"specialize",YES)];
    MTLComputePipelineDescriptor *cs=[MTLComputePipelineDescriptor new];
    cs.binaryArchives=@[archive];
    for (unsigned i=0;i<3;++i) {
        cs.computeFunction=functions[i];
        error=nil;
        CHECK(![d newComputePipelineStateWithDescriptor:cs options:MTLPipelineOptionFailOnBinaryArchiveMiss
            reflection:NULL error:&error] && error);
        start=now();
        CHECK([archive addComputePipelineFunctionsWithDescriptor:cs error:NULL]);
        printf("Archive cold CS %u %llu ns\n",i,now()-start);
    }
    MTLRenderPipelineDescriptor *rs=[MTLRenderPipelineDescriptor new];
    rs.vertexFunction=[tri newFunctionWithName:@"tri_vs"];
    rs.fragmentFunction=[tri newFunctionWithName:@"tri_fs"];
    rs.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    start=now();
    CHECK([archive addRenderPipelineFunctionsWithDescriptor:rs error:NULL]);
    printf("Archive cold render %llu ns\n",now()-start);
    rs.binaryArchives=@[archive];
    rs.colorAttachments[0].pixelFormat=MTLPixelFormatRGB10A2Unorm;
    error=nil;
    CHECK(![d newRenderPipelineStateWithDescriptor:rs options:MTLPipelineOptionFailOnBinaryArchiveMiss
        reflection:NULL error:&error] && error);
    CHECK([archive serializeToURL:url error:NULL]);
    NSMutableData *bad=[NSMutableData dataWithContentsOfURL:url];
    CHECK(bad.length>32);
    ((uint8_t *)bad.mutableBytes)[32]^=1;
    descriptor.url=[url URLByAppendingPathExtension:@"bad"];
    CHECK([bad writeToURL:descriptor.url atomically:YES]);
    CHECK([NSFileManager.defaultManager setAttributes:@{NSFilePosixPermissions:@0600}
        ofItemAtPath:descriptor.url.path error:NULL]);
    error=nil;
    CHECK(![d newBinaryArchiveWithDescriptor:descriptor error:&error] && error);
    CHECK(audit_passed(audit_loaded_images()));
    return 0;
}
