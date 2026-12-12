#import "NTKDiagViewController.h"
#include "../ntk_shared.h"

@implementation NTKDiagViewController {
    UITextView *_tv;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"Диагностика";
    self.view.backgroundColor = [UIColor systemBackgroundColor];

    _tv = [[UITextView alloc] initWithFrame:self.view.bounds];
    _tv.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _tv.editable = NO;
    _tv.alwaysBounceVertical = YES;
    _tv.font = [UIFont monospacedSystemFontOfSize:10 weight:UIFontWeightRegular];
    _tv.textColor = [UIColor labelColor];
    _tv.backgroundColor = [UIColor systemBackgroundColor];
    [self.view addSubview:_tv];

    UIBarButtonItem *share = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAction
                                                                           target:self action:@selector(shareTapped:)];
    UIBarButtonItem *refresh = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemRefresh
                                                                             target:self action:@selector(reload)];
    UIBarButtonItem *trash = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemTrash
                                                                           target:self action:@selector(clearTapped)];
    self.navigationItem.rightBarButtonItems = @[share, refresh, trash];
    [self reload];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self reload];
}

- (void)reload {
    NSString *text = nil;
    NSFileHandle *fh = [NSFileHandle fileHandleForReadingAtPath:@NTK_DIAG_LOG];
    if (fh) {
        unsigned long long size = [fh seekToEndOfFile];
        unsigned long long cap = 200 * 1024;
        [fh seekToFileOffset:(size > cap ? size - cap : 0)];
        NSData *data = [fh readDataToEndOfFile];
        [fh closeFile];
        text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        if (!text) text = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
    }
    NSString *head = [NSString stringWithFormat:@"Версия твика: %s\nФайл: %s\n\n", NTK_VERSION, NTK_DIAG_LOG];
    if (text.length == 0) {
        text = @"Журнал пуст или демон ещё не создал файл.\nЕсли так остаётся после перезапуска телефона/респринга — демон не запущен (проверь postinst/launchctl).";
    }
    _tv.text = [head stringByAppendingString:text];
    // прокрутить в конец — самые свежие записи внизу
    if (_tv.text.length > 0) [_tv scrollRangeToVisible:NSMakeRange(_tv.text.length - 1, 1)];
}

- (void)shareTapped:(UIBarButtonItem *)sender {
    NSMutableArray *items = [NSMutableArray array];
    NSFileManager *fm = [NSFileManager defaultManager];
    if ([fm fileExistsAtPath:@NTK_DIAG_LOG]) [items addObject:[NSURL fileURLWithPath:@NTK_DIAG_LOG]];
    NSArray *reports = [fm contentsOfDirectoryAtPath:@NTK_REPORT_DIR error:nil];
    for (NSString *r in reports) {
        [items addObject:[NSURL fileURLWithPath:[@NTK_REPORT_DIR stringByAppendingPathComponent:r]]];
    }
    if (items.count == 0) return;
    UIActivityViewController *vc = [[UIActivityViewController alloc] initWithActivityItems:items
                                                                     applicationActivities:nil];
    vc.popoverPresentationController.barButtonItem = sender;
    [self presentViewController:vc animated:YES completion:nil];
}

- (void)clearTapped {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"Очистить журнал?"
                                                               message:@"Файлы отчётов iOS (папка reports) останутся."
                                                        preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:@"Отмена" style:UIAlertActionStyleCancel handler:nil]];
    [a addAction:[UIAlertAction actionWithTitle:@"Очистить" style:UIAlertActionStyleDestructive handler:^(UIAlertAction *x) {
        NSFileHandle *fh = [NSFileHandle fileHandleForWritingAtPath:@NTK_DIAG_LOG];
        [fh truncateFileAtOffset:0];
        [fh closeFile];
        [self reload];
    }]];
    [self presentViewController:a animated:YES completion:nil];
}

@end
