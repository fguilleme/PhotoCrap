#import "PCRPreviewReader.h"
#import <QuickLookUI/QuickLookUI.h>

@interface PCRPreviewProvider : QLPreviewProvider <QLPreviewingController>
@end
@implementation PCRPreviewProvider
- (void)providePreviewForFileRequest:(QLFilePreviewRequest *)request
                   completionHandler:(void (^)(QLPreviewReply *, NSError *))handler
{
    NSURL *url = request.fileURL;
    dispatch_async(PCRPreviewQueue(), ^{
      @autoreleasepool {
          NSError *        error   = nil;
          PCRPreviewImage *preview = PCRReadPreview(url, 1280, &error);
          if (!preview) {
              handler(nil, error);
              return;
          }
          QLPreviewReply *reply = [[QLPreviewReply alloc]
              initWithContextSize:preview.size
                         isBitmap:YES
                     drawingBlock:^BOOL(CGContextRef context, QLPreviewReply *, NSError **) {
                       [preview drawInContext:context];
                       return YES;
                     }];
          if (preview.sourceOnly)
              reply.title = [url.lastPathComponent
                  stringByAppendingString:
                      @" — Source layer preview · Save in PhotoCrap for the final image"];
          handler(reply, nil);
      }
    });
}
@end
