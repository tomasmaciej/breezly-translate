#pragma once

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface MLKRemoteModel : NSObject
@end

@interface MLKModelDownloadConditions : NSObject
- (instancetype)initWithAllowsCellularAccess:(BOOL)allowsCellularAccess
                 allowsBackgroundDownloading:(BOOL)allowsBackgroundDownloading;
@end

@interface MLKModelManager : NSObject
+ (instancetype)modelManager;
- (BOOL)isModelDownloaded:(MLKRemoteModel*)remoteModel;
@end

NS_ASSUME_NONNULL_END
