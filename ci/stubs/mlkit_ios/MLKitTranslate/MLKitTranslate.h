#pragma once

#import <Foundation/Foundation.h>
#import <MLKitCommon/MLKitCommon.h>

NS_ASSUME_NONNULL_BEGIN

typedef NSString* MLKTranslateLanguage NS_TYPED_ENUM;

FOUNDATION_EXPORT MLKTranslateLanguage const MLKTranslateLanguageEnglish;
FOUNDATION_EXPORT MLKTranslateLanguage const MLKTranslateLanguageChinese;

FOUNDATION_EXPORT NSSet<MLKTranslateLanguage>* MLKTranslateAllLanguages(void);

@interface MLKTranslateRemoteModel : MLKRemoteModel
+ (instancetype)translateRemoteModelWithLanguage:(MLKTranslateLanguage)language;
@end

@interface MLKTranslatorOptions : NSObject
- (instancetype)initWithSourceLanguage:(MLKTranslateLanguage)sourceLanguage
                        targetLanguage:(MLKTranslateLanguage)targetLanguage;
@end

@interface MLKTranslator : NSObject
+ (instancetype)translatorWithOptions:(MLKTranslatorOptions*)options;
- (void)downloadModelIfNeededWithConditions:(MLKModelDownloadConditions*)conditions
                                 completion:(void (^)(NSError* _Nullable error))completion;
- (void)translateText:(NSString*)text
           completion:(void (^)(NSString* _Nullable result, NSError* _Nullable error))completion;
@end

NS_ASSUME_NONNULL_END
