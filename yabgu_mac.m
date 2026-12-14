// yabgu_mac.m
// https://github.com/kyzenia
//
// Yabgu's window on macOS, made with AppKit (Cocoa). The cipher itself is in
// yabgu_core.c, the same file Linux, Windows and Android use, so the
// encrypted files are the same everywhere. This file only puts a face on it,
// the same face as on the other systems:
//   - choose a file (or drop it on the window, or on Yabgu in the Dock, or
//     use "Open With" in the Finder)
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread, with a progress bar
//     and a Cancel button
// Like on the other systems, the new file goes next to the original
// (encrypting adds ".yabgu", decrypting takes it off), and the original is
// deleted once the new file is safely on the disk.
//
// Safety choices:
//   - Nothing goes over the network. The window isn't restored after a
//     restart (macOS would save its state).
//   - The seed and key fields are macOS password fields while hidden: other
//     apps can't read the keyboard while you type in them, and their text
//     can't be copied. A seed or key copied once shown is marked so clipboard
//     managers that honor the marks (nspasteboard.org) skip it, stays on this
//     Mac (no Universal Clipboard), and is cleared after 30 seconds, and when
//     Yabgu closes, unless something else was copied since.
//   - No spell checking, autocorrect, text predictions or Writing Tools in
//     the fields.
//   - Every copy of the seed and key that Yabgu itself makes in C is wiped
//     before it's freed.
//   - Error messages never depend on whether the seed or key is right.

#import <Cocoa/Cocoa.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "yabgu_core.h"

#define CLEAR_SECONDS 30

static NSString *const SEED_HELP =
    @"The seed must be a whole number of up to 4,000 digits, with an optional minus sign.";
static NSString *const KEY_HELP =
    @"The key must be numbers with single dots between them, like 987.1.242 "
    @"(up to 256 numbers of up to 18 digits).";

// Marks for clipboard managers (https://nspasteboard.org): "concealed" means
// a password-like secret, "transient" means don't keep it in any history.
static NSPasteboardType const CONCEALED = @"org.nspasteboard.ConcealedType";
static NSPasteboardType const TRANSIENT = @"org.nspasteboard.TransientType";

/* ---------- colors ---------- */

// The Android app's colors (Material 3 steel gray), one set for light
// windows and one for dark, like the Linux and Windows apps.
static NSColor *hex(unsigned rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 0xFF) / 255.0 green:((rgb >> 8) & 0xFF) / 255.0
                                blue:(rgb & 0xFF) / 255.0 alpha:1];
}

static BOOL isDark(NSAppearance *appearance) {
    NSAppearanceName name = [appearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua,
                                                                            NSAppearanceNameDarkAqua]];
    return [name isEqualToString:NSAppearanceNameDarkAqua];
}

// The "success" color of the status line.
static NSColor *steel(void) {
    return [NSColor colorWithName:@"YabguSteel" dynamicProvider:^NSColor *(NSAppearance *a) {
        return isDark(a) ? hex(0xBAC9D1) : hex(0x536068);
    }];
}

// A rounded button filled with one of those colors: the button that fits the
// chosen file is filled with the main color, the other with the softer
// "tonal" one.
@interface FilledButton : NSButton
@property(nonatomic) BOOL tonal;
- (void)refresh;
@end

@implementation FilledButton

- (instancetype)initWithTitle:(NSString *)title tonal:(BOOL)tonal target:(id)target action:(SEL)action {
    if ((self = [super initWithFrame:NSZeroRect])) {
        _tonal = tonal;
        self.title = title;
        self.target = target;
        self.action = action;
        self.bordered = NO;
        ((NSButtonCell *)self.cell).highlightsBy = NSNoCellMask;   // the fill shows the press instead
        self.translatesAutoresizingMaskIntoConstraints = NO;
        [self.heightAnchor constraintEqualToConstant:36].active = YES;
        [self refresh];
    }
    return self;
}

- (BOOL)dark { return isDark(self.effectiveAppearance); }

- (CGFloat)alpha { return self.enabled ? 1 : 0.38; }

- (void)drawRect:(NSRect)dirty {
    BOOL dark = [self dark], pressed = self.cell.highlighted;
    unsigned fill = self.tonal ? (pressed ? (dark ? 0x363E42 : 0xC6CED3) : (dark ? 0x40484C : 0xDCE4E9))
                               : (pressed ? (dark ? 0xA9B8C0 : 0x47545C) : (dark ? 0xBAC9D1 : 0x536068));
    [[hex(fill) colorWithAlphaComponent:[self alpha]] setFill];
    CGFloat r = NSHeight(self.bounds) / 2;
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:r yRadius:r] fill];
    [super drawRect:dirty];
}

// The title, in the color that goes with the fill.
- (void)refresh {
    BOOL dark = [self dark];
    unsigned text = self.tonal ? (dark ? 0xDCE4E9 : 0x40484C) : (dark ? 0x253239 : 0xFFFFFF);
    NSMutableParagraphStyle *centered = [[NSMutableParagraphStyle alloc] init];
    centered.alignment = NSTextAlignmentCenter;
    self.attributedTitle = [[NSAttributedString alloc] initWithString:self.title attributes:@{
        NSForegroundColorAttributeName: [hex(text) colorWithAlphaComponent:[self alpha]],
        NSFontAttributeName: [NSFont systemFontOfSize:14 weight:NSFontWeightMedium],
        NSParagraphStyleAttributeName: centered,
    }];
    self.needsDisplay = YES;
}

- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    [self refresh];
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    [self refresh];
}

@end



/* ---------- text views that copy with care ---------- */

@protocol Guard
- (void)copyText:(NSString *)text from:(NSTextView *)view;
@end

// The editor of a shown seed or key field: copying goes through Yabgu (so
// the copy gets the marks and the timer), nothing can be dragged out, and
// the right-click menu has nothing that sends text away.
@interface GuardedTextView : NSTextView
@property(nonatomic, weak) id<Guard> guard;
@end

@implementation GuardedTextView

- (NSString *)selectedText {
    NSMutableString *text = [NSMutableString string];
    for (NSValue *v in self.selectedRanges) {
        NSRange r = v.rangeValue;
        if (r.length) [text appendString:[self.string substringWithRange:r]];
    }
    return text;
}

- (void)copy:(id)sender {
    (void)sender;
    NSString *text = [self selectedText];
    if (text.length) [self.guard copyText:text from:self];
}

- (void)cut:(id)sender {
    NSString *text = [self selectedText];
    if (!text.length) return;
    [self copy:sender];
    if (self.isEditable) [self delete:sender];
}

- (BOOL)dragSelectionWithEvent:(NSEvent *)event offset:(NSSize)offset slideBack:(BOOL)slide {
    (void)event;
    (void)offset;
    (void)slide;
    return NO;
}

- (NSMenu *)menuForEvent:(NSEvent *)event {
    (void)event;
    NSMenu *menu = [[NSMenu alloc] init];
    [menu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@""];
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@""];
    return menu;
}

// Services (the app menu's, or Writing Tools) get nothing from here.
- (id)validRequestorForSendType:(NSPasteboardType)sendType returnType:(NSPasteboardType)returnType {
    (void)sendType;
    (void)returnType;
    return nil;
}

@end

// Turns off everything that could change, save or send what's typed.
static void quiet(NSTextView *view) {
    view.richText = NO;
    view.importsGraphics = NO;
    view.allowsUndo = NO;
    view.usesFontPanel = NO;
    view.usesRuler = NO;
    view.continuousSpellCheckingEnabled = NO;
    view.grammarCheckingEnabled = NO;
    view.automaticSpellingCorrectionEnabled = NO;
    view.automaticQuoteSubstitutionEnabled = NO;
    view.automaticDashSubstitutionEnabled = NO;
    view.automaticTextReplacementEnabled = NO;
    view.automaticLinkDetectionEnabled = NO;
    view.automaticDataDetectionEnabled = NO;
    view.smartInsertDeleteEnabled = NO;
    view.automaticTextCompletionEnabled = NO;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) view.inlinePredictionType = NSTextInputTraitTypeNo;
#endif
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    if (@available(macOS 15.0, *)) view.writingToolsBehavior = NSWritingToolsBehaviorNone;
#endif
}

/* ---------- a seed or key field with an eye button ---------- */

@interface SecretField : NSView
@property(nonatomic, strong) NSSecureTextField *secure;
@property(nonatomic, strong) NSTextField *plain;
@property(nonatomic, strong) NSButton *eye;
@property(nonatomic, copy) NSString *text;
@property(nonatomic, readonly) NSTextField *active;
@end

@implementation SecretField

- (instancetype)initWithPlaceholder:(NSString *)placeholder label:(NSString *)label {
    if ((self = [super initWithFrame:NSZeroRect])) {
        self.translatesAutoresizingMaskIntoConstraints = NO;
        _secure = [[NSSecureTextField alloc] initWithFrame:NSZeroRect];
        _plain = [[NSTextField alloc] initWithFrame:NSZeroRect];
        for (NSTextField *f in @[_secure, _plain]) {
            f.placeholderString = placeholder;
            f.translatesAutoresizingMaskIntoConstraints = NO;
            f.font = [NSFont systemFontOfSize:14];
            f.usesSingleLineMode = YES;
            f.cell.scrollable = YES;
            f.cell.wraps = NO;
            f.accessibilityLabel = label;
            f.automaticTextCompletionEnabled = NO;
            [self addSubview:f];
            [NSLayoutConstraint activateConstraints:@[
                [f.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
                [f.topAnchor constraintEqualToAnchor:self.topAnchor],
                [f.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
            ]];
        }
        _plain.hidden = YES;
        _eye = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"eye"
                                                    accessibilityDescription:@"Show"]
                                  target:self action:@selector(toggle:)];
        _eye.bordered = NO;
        _eye.translatesAutoresizingMaskIntoConstraints = NO;
        _eye.toolTip = @"Show";
        [self addSubview:_eye];
        [NSLayoutConstraint activateConstraints:@[
            [_secure.trailingAnchor constraintEqualToAnchor:_eye.leadingAnchor constant:-6],
            [_plain.trailingAnchor constraintEqualToAnchor:_eye.leadingAnchor constant:-6],
            [_eye.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
            [_eye.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_eye.widthAnchor constraintEqualToConstant:24],
        ]];
    }
    return self;
}

- (NSTextField *)active { return self.plain.hidden ? self.secure : self.plain; }

- (NSString *)text { return self.active.stringValue; }

- (void)setText:(NSString *)text {
    self.secure.stringValue = text;
    self.plain.stringValue = self.plain.hidden ? @"" : text;
}

- (void)toggle:(id)sender {
    (void)sender;
    BOOL show = self.plain.hidden;
    NSTextField *from = self.active, *to = show ? self.plain : self.secure;
    BOOL focused = from.currentEditor != nil;
    to.stringValue = from.stringValue;
    from.stringValue = @"";                 // only one field holds the text
    from.hidden = YES;
    to.hidden = NO;
    self.eye.image = [NSImage imageWithSystemSymbolName:show ? @"eye.slash" : @"eye"
                               accessibilityDescription:show ? @"Hide" : @"Show"];
    self.eye.toolTip = show ? @"Hide" : @"Show";
    if (focused) [self.window makeFirstResponder:to];
}

- (void)setEnabled:(BOOL)enabled {
    self.secure.enabled = enabled;
    self.plain.enabled = enabled;
    self.eye.enabled = enabled;
}

- (void)focus { [self.window makeFirstResponder:self.active]; }

@end
/* ---------- the drop area ---------- */

@protocol Dropper
- (BOOL)canTakeDrop;
- (void)takeURL:(NSURL *)url;
@end

// The dashed box in the middle of the window. Files dropped on it are taken.
@interface DropArea : NSView
@property(nonatomic, weak) id<Dropper> dropper;
@property(nonatomic) BOOL hovering;
@end

@implementation DropArea

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    return self;
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    NSRect r = NSInsetRect(self.bounds, 1, 1);
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:r xRadius:12 yRadius:12];
    BOOL dark = isDark(self.effectiveAppearance);
    NSColor *accent = hex(dark ? 0xBAC9D1 : 0x536068);
    if (self.hovering) {
        [[accent colorWithAlphaComponent:0.10] setFill];
        [path fill];
    }
    [(self.hovering ? accent : [NSColor colorWithWhite:0.5 alpha:0.45]) setStroke];
    path.lineWidth = 2;
    const CGFloat dash[] = {6, 4};
    [path setLineDash:dash count:2 phase:0];
    [path stroke];
}

- (NSURL *)fileIn:(id<NSDraggingInfo>)info {
    NSArray<NSURL *> *urls = [info.draggingPasteboard readObjectsForClasses:@[NSURL.class]
                                                                    options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    return urls.firstObject;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    if (![self.dropper canTakeDrop] || ![self fileIn:info]) return NSDragOperationNone;
    self.hovering = YES;
    self.needsDisplay = YES;
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)info {
    (void)info;
    self.hovering = NO;
    self.needsDisplay = YES;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    self.hovering = NO;
    self.needsDisplay = YES;
    NSURL *url = [self fileIn:info];
    if (!url || ![self.dropper canTakeDrop]) return NO;
    [self.dropper takeURL:url];
    return YES;
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    self.needsDisplay = YES;
}

@end

/* ---------- one Encrypt or Decrypt ---------- */

// Handed to the worker thread. The atomics are shared with the window.
typedef struct {
    char *in, *out;                 // file paths (UTF-8)
    char *seed, *key;               // copies, wiped by jobFree()
    int decrypt;
    YabguResult result;
    int error, deleteError;
    atomic_int stage, permille, cancel;
} Job;

static void wipeFree(char *s) {
    if (!s) return;
    yabgu_wipe(s, strlen(s));
    free(s);
}

static void jobFree(Job *job) {
    if (!job) return;
    free(job->in);
    free(job->out);
    wipeFree(job->seed);
    wipeFree(job->key);
    yabgu_wipe(job, sizeof(*job));
    free(job);
}

// Runs on the worker thread, about once per megabyte.
static int onProgress(void *user, YabguStage stage, double fraction) {
    Job *job = user;
    atomic_store(&job->stage, (int)stage);
    atomic_store(&job->permille, (int)(fraction * 1000));
    return atomic_load(&job->cancel);
}

// A NUL-terminated copy of a string's UTF-8 that can be wiped.
static char *cCopy(NSString *s) {
    const char *utf8 = s.UTF8String ? s.UTF8String : "";
    size_t n = strlen(utf8);
    char *copy = malloc(n + 1);
    if (copy) memcpy(copy, utf8, n + 1);
    return copy;
}

static NSString *nameOf(const char *path) {
    NSString *p = [NSFileManager.defaultManager stringWithFileSystemRepresentation:path length:strlen(path)];
    return p.lastPathComponent;
}

static BOOL isYabguFile(NSString *path) {
    NSString *name = path.lastPathComponent;
    return [name hasSuffix:@YABGU_SUFFIX] && name.length > strlen(YABGU_SUFFIX);
}

/* ---------- the app ---------- */

@interface Yabgu : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate, Guard, Dropper>
@property(nonatomic, strong) NSWindow *window;
@property(nonatomic, strong) DropArea *drop;
@property(nonatomic, strong) NSImageView *icon;
@property(nonatomic, strong) NSTextField *fileName, *fileInfo;
@property(nonatomic, strong) NSButton *choose;
@property(nonatomic, strong) SecretField *seed, *key;
@property(nonatomic, strong) NSTextField *seedLabel, *keyLabel;
@property(nonatomic, strong) GuardedTextView *fieldEditor;   // for a shown seed or key
@property(nonatomic, strong) FilledButton *encrypt, *decrypt;
@property(nonatomic, strong) NSStackView *progressRow;
@property(nonatomic, strong) NSProgressIndicator *progress;
@property(nonatomic, strong) NSTextField *progressText;
@property(nonatomic, strong) NSButton *cancel;
@property(nonatomic, strong) NSTextField *status;
@property(nonatomic, copy) NSString *path;    // the chosen file, or nil
@property(nonatomic) Job *running;            // the job on the worker thread, or NULL
@property(nonatomic, strong) NSTimer *progressTimer;
@property(nonatomic) BOOL closeWhenDone, quitWhenDone;
@property(nonatomic) NSInteger copiedChange;  // the clipboard's change count after our copy, or -1
@property(nonatomic, strong) NSTimer *clearTimer;
@property(nonatomic, strong) NSMutableArray<NSURL *> *pendingOpen;   // files opened before the window was ready
@end

typedef enum { NOTE, GOOD, BAD } Tone;

@implementation Yabgu

/* ---------- small helpers ---------- */

- (void)say:(Tone)tone text:(NSString *)text {
    self.status.stringValue = text;
    self.status.textColor = tone == BAD ? NSColor.systemRedColor
                          : tone == GOOD ? steel() : NSColor.secondaryLabelColor;
}

// The button that fits the chosen file gets the main color: Decrypt for a
// ".yabgu" file, else Encrypt.
- (void)suggest {
    BOOL dec = self.path && isYabguFile(self.path);
    self.encrypt.tonal = dec;
    self.decrypt.tonal = !dec;
    [self.encrypt refresh];
    [self.decrypt refresh];
}

// Shows a file in the drop area: its icon, name, size and folder.
- (void)setFile:(NSString *)path {
    self.path = path;
    if (!path) {
        self.icon.image = [NSImage imageWithSystemSymbolName:@"doc" accessibilityDescription:nil];
        self.icon.contentTintColor = NSColor.secondaryLabelColor;
        self.fileName.stringValue = @"Drop a file here";
        self.fileInfo.stringValue = @"or choose one";
        self.choose.title = @"Choose File…";
    } else {
        NSFileManager *fm = NSFileManager.defaultManager;
        NSDictionary *attrs = [fm attributesOfItemAtPath:path error:NULL];
        NSString *size = attrs ? [NSByteCountFormatter stringFromByteCount:(long long)attrs.fileSize
                                                                countStyle:NSByteCountFormatterCountStyleFile]
                               : @"?";
        NSString *dir = [fm displayNameAtPath:path.stringByDeletingLastPathComponent];
        // A ".yabgu" file gets Yabgu's own icon; others, the Finder's icon.
        self.icon.image = isYabguFile(path) ? NSApp.applicationIconImage : [NSWorkspace.sharedWorkspace iconForFile:path];
        self.icon.contentTintColor = nil;
        self.fileName.stringValue = path.lastPathComponent;
        self.fileInfo.stringValue = [NSString stringWithFormat:@"%@, in %@", size, dir];
        self.choose.title = @"Choose Another File…";
    }
    [self suggest];
}

// Takes a file the user picked or dropped. Only files on this Mac.
- (void)takeURL:(NSURL *)url {
    if (!url.isFileURL) {
        [self say:BAD text:@"Yabgu can only open files that are on this Mac."];
        return;
    }
    NSString *path = url.path;
    BOOL folder = NO;
    struct stat st;
    if ([NSFileManager.defaultManager fileExistsAtPath:path isDirectory:&folder] && !folder &&
        stat(url.fileSystemRepresentation, &st) == 0 && S_ISREG(st.st_mode)) {
        [self setFile:path];
        [self say:NOTE text:@" "];
        [self.seed focus];
    } else {
        [self say:BAD text:[NSString stringWithFormat:@"“%@” isn't a file. Choose a file, not a folder.",
                                                      path.lastPathComponent]];
    }
}

- (BOOL)canTakeDrop { return !self.running; }

- (void)field:(SecretField *)field error:(NSString *)help {
    (field == self.seed ? self.seedLabel : self.keyLabel).textColor = NSColor.systemRedColor;
    [field focus];
    [self say:BAD text:help];
}

- (void)controlTextDidChange:(NSNotification *)note {
    NSTextField *f = note.object;
    if (f == self.seed.secure || f == self.seed.plain) self.seedLabel.textColor = NSColor.labelColor;
    if (f == self.key.secure || f == self.key.plain) self.keyLabel.textColor = NSColor.labelColor;
}

- (void)setBusy:(BOOL)on {
    for (NSButton *b in @[self.choose, self.encrypt, self.decrypt]) b.enabled = !on;
    self.seed.enabled = !on;
    self.key.enabled = !on;
    self.progressRow.hidden = !on;
    self.cancel.enabled = YES;
    if (on) {
        self.progress.doubleValue = 0;
        [self.window makeFirstResponder:self.cancel];
    }
}

/* ---------- the clipboard (a seed or key, copied while shown) ---------- */

- (void)forgetCopied {
    [self.clearTimer invalidate];
    self.clearTimer = nil;
    self.copiedChange = -1;
}

// Clears a seed or key that Yabgu copied, if it's still on the clipboard.
- (BOOL)clearCopied {
    BOOL ours = self.copiedChange >= 0 && NSPasteboard.generalPasteboard.changeCount == self.copiedChange;
    if (ours) [NSPasteboard.generalPasteboard clearContents];
    [self forgetCopied];
    return ours;
}

- (void)onClearTimer:(NSTimer *)timer {
    (void)timer;
    self.clearTimer = nil;
    if ([self clearCopied] && !self.running) [self say:NOTE text:@"Yabgu cleared the copied text from the clipboard."];
}

- (void)putOnClipboard:(NSString *)text {
    [self forgetCopied];
    NSPasteboard *pb = NSPasteboard.generalPasteboard;
    // Not to the user's other Apple devices (Universal Clipboard).
    [pb prepareForNewContentsWithOptions:NSPasteboardContentsCurrentHostOnly];
    [pb declareTypes:@[NSPasteboardTypeString, CONCEALED, TRANSIENT] owner:nil];
    [pb setString:text forType:NSPasteboardTypeString];
    [pb setString:@"" forType:CONCEALED];
    [pb setString:@"" forType:TRANSIENT];
    self.copiedChange = pb.changeCount;
    self.clearTimer = [NSTimer scheduledTimerWithTimeInterval:CLEAR_SECONDS target:self
                                                     selector:@selector(onClearTimer:) userInfo:nil repeats:NO];
}

- (void)copyText:(NSString *)text from:(NSTextView *)view {
    (void)view;
    [self putOnClipboard:text];
    [self say:NOTE text:[NSString stringWithFormat:@"Copied. Yabgu clears it from the clipboard in %d seconds.",
                                                   CLEAR_SECONDS]];
}

// A shown seed or key field edits with a GuardedTextView, so its copies get
// the care above. (A hidden one keeps macOS's own password editor.)
- (id)windowWillReturnFieldEditor:(NSWindow *)window toObject:(id)client {
    (void)window;
    if (client == self.seed.plain || client == self.key.plain) {
        if (!self.fieldEditor) {
            self.fieldEditor = [[GuardedTextView alloc] initWithFrame:NSZeroRect];
            self.fieldEditor.fieldEditor = YES;
            self.fieldEditor.guard = self;
            quiet(self.fieldEditor);
        }
        return self.fieldEditor;
    }
    return nil;
}

/* ---------- choosing a file ---------- */

- (void)onChoose:(id)sender {
    (void)sender;
    if (self.running) return;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Choose a File to Encrypt or Decrypt";
    panel.message = @"Choose a file to encrypt or decrypt";
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.treatsFilePackagesAsDirectories = NO;
    if (self.path) panel.directoryURL = [NSURL fileURLWithPath:self.path.stringByDeletingLastPathComponent isDirectory:YES];
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
        if (r == NSModalResponseOK && panel.URL && !self.running) [self takeURL:panel.URL];
    }];
}

// "Open With" in the Finder, or files dropped on Yabgu in the Dock.
- (void)application:(NSApplication *)app openURLs:(NSArray<NSURL *> *)urls {
    (void)app;
    if (!self.window) {
        if (!self.pendingOpen) self.pendingOpen = [NSMutableArray array];
        [self.pendingOpen addObjectsFromArray:urls];
        return;
    }
    [self.window makeKeyAndOrderFront:nil];
    if (urls.count == 0 || self.running) return;
    [self takeURL:urls.firstObject];
    if (urls.count > 1) [self say:NOTE text:@"Yabgu takes one file at a time, so it took the first one."];
}

/* ---------- encrypting and decrypting ---------- */

// The progress bar follows the worker, ten times a second.
- (void)onProgressTimer:(NSTimer *)timer {
    (void)timer;
    Job *job = self.running;
    if (!job) return;
    if (atomic_load(&job->cancel)) {
        self.progressText.stringValue = @"Cancelling…";
    } else if (atomic_load(&job->stage) == YABGU_STRETCHING) {
        self.progress.indeterminate = YES;
        [self.progress startAnimation:nil];
        self.progressText.stringValue = @"Stretching your seed and key…";
    } else {
        int permille = atomic_load(&job->permille);
        if (self.progress.indeterminate) {
            [self.progress stopAnimation:nil];
            self.progress.indeterminate = NO;
        }
        self.progress.doubleValue = permille / 10.0;
        self.progressText.stringValue = [NSString stringWithFormat:@"%@… %d%%",
                                                  job->decrypt ? @"Decrypting" : @"Encrypting", permille / 10];
    }
}

- (void)run:(int)decrypt {
    if (self.running) return;
    if (!self.path) {
        [self say:NOTE text:@"Choose a file first."];
        [self.window makeFirstResponder:self.choose];
        return;
    }
    self.seedLabel.textColor = NSColor.labelColor;
    self.keyLabel.textColor = NSColor.labelColor;
    const char *in = self.path.fileSystemRepresentation;
    char *out = NULL;
    if (yabgu_output_name(in, decrypt, &out) != YABGU_OK) {
        [self say:BAD text:@"Only files whose names end with “.yabgu” can be decrypted."];
        return;
    }
    struct stat st;
    if (lstat(out, &st) == 0) {
        [self say:BAD text:[NSString stringWithFormat:@"“%@” already exists. Move or rename it first.", nameOf(out)]];
        free(out);
        return;
    }

    // The same checks the engine makes, but before the slow part.
    Job *job = calloc(1, sizeof(Job));
    if (job) {
        job->seed = cCopy(self.seed.text);
        job->key = cCopy(self.key.text);
        job->in = strdup(in);
        job->out = out;
    } else {
        free(out);
    }
    if (!job || !job->seed || !job->key || !job->in) {
        jobFree(job);
        [self say:BAD text:@"Not enough free memory. Yabgu needs about 350 MB. Close some apps and try again."];
        return;
    }
    if (yabgu_check_seed(job->seed) != YABGU_OK) {
        jobFree(job);
        [self field:self.seed error:SEED_HELP];
        return;
    }
    if (yabgu_check_key(job->key) != YABGU_OK) {
        jobFree(job);
        [self field:self.key error:KEY_HELP];
        return;
    }
    job->decrypt = decrypt;
    atomic_init(&job->stage, YABGU_STRETCHING);
    atomic_init(&job->permille, 0);
    atomic_init(&job->cancel, 0);

    self.running = job;
    [self setBusy:YES];
    [self say:NOTE text:@" "];
    [self onProgressTimer:nil];
    self.progressTimer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self
                                                        selector:@selector(onProgressTimer:) userInfo:nil repeats:YES];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        job->result = yabgu_crypt_file(job->in, job->out, job->seed, job->key, job->decrypt, onProgress, job,
                                       &job->error, &job->deleteError);
        dispatch_async(dispatch_get_main_queue(), ^{
            [self done:job];
            jobFree(job);
        });
    });
}

// Back on the window's thread.
- (void)done:(Job *)job {
    self.running = NULL;
    [self.progressTimer invalidate];
    self.progressTimer = nil;
    [self.progress stopAnimation:nil];
    [self setBusy:NO];
    if (self.quitWhenDone) {
        [NSApp replyToApplicationShouldTerminate:YES];
        return;
    }
    if (self.closeWhenDone) {
        [self.window close];
        return;
    }

    NSString *in = nameOf(job->in), *out = nameOf(job->out);
    NSString *why = [NSString stringWithUTF8String:strerror(job->error)];
    switch (job->result) {
    case YABGU_OK:
        // The new file, ready for the next step.
        [self setFile:[NSFileManager.defaultManager stringWithFileSystemRepresentation:job->out
                                                                                 length:strlen(job->out)]];
        if (job->deleteError) {
            [self say:BAD text:[NSString stringWithFormat:
                @"%@ and saved as “%@”, but the original “%@” couldn't be deleted (%s). Please delete it yourself.",
                job->decrypt ? @"Decrypted" : @"Encrypted", out, in, strerror(job->deleteError)]];
        } else if (job->decrypt) {
            [self say:GOOD text:[NSString stringWithFormat:
                @"Decrypted and saved as “%@”; “%@” was deleted. If it's garbage, the seed or key was wrong: "
                @"encrypt it with the same ones to get “%@” back.", out, in, in]];
        } else {
            [self say:GOOD text:[NSString stringWithFormat:@"Encrypted and saved as “%@”; the original was deleted.", out]];
        }
        break;
    case YABGU_BAD_SEED:
        [self field:self.seed error:SEED_HELP];
        break;
    case YABGU_BAD_KEY:
        [self field:self.key error:KEY_HELP];
        break;
    case YABGU_NOT_YABGU:
        [self say:BAD text:@"Only files whose names end with “.yabgu” can be decrypted."];
        break;
    case YABGU_NO_INPUT:
        [self say:BAD text:[NSString stringWithFormat:@"Couldn't open “%@” (%@).", in, why]];
        break;
    case YABGU_NOT_A_FILE:
        [self say:BAD text:[NSString stringWithFormat:@"“%@” isn't a regular file. If it's a link, choose the file it points to.", in]];
        break;
    case YABGU_OUTPUT_EXISTS:
        [self say:BAD text:[NSString stringWithFormat:@"“%@” already exists. Move or rename it first.", out]];
        break;
    case YABGU_NO_OUTPUT:
        [self say:BAD text:[NSString stringWithFormat:@"Couldn't create “%@” (%@). Nothing was changed.", out, why]];
        break;
    case YABGU_READ_FAILED:
        [self say:BAD text:[NSString stringWithFormat:@"Couldn't read “%@” (%@). Nothing was changed.", in, why]];
        break;
    case YABGU_WRITE_FAILED:
        [self say:BAD text:[NSString stringWithFormat:
            @"Couldn't write “%@” (%@). It was removed, and “%@” was left as it was.", out, why, in]];
        break;
    case YABGU_NO_MEMORY:
        [self say:BAD text:@"Not enough free memory. Yabgu needs about 350 MB. Close some apps and try again."];
        break;
    case YABGU_KDF_FAILED:
        [self say:BAD text:@"Argon2id failed, so nothing was changed. Try again."];
        break;
    case YABGU_CANCELLED:
        [self say:NOTE text:@"Cancelled. Nothing was changed."];
        break;
    }
}

- (void)onEncrypt:(id)sender { (void)sender; [self run:0]; }
- (void)onDecrypt:(id)sender { (void)sender; [self run:1]; }

- (void)onCancel:(id)sender {
    (void)sender;
    if (!self.running) return;
    atomic_store(&self.running->cancel, 1);
    self.cancel.enabled = NO;
    [self onProgressTimer:nil];
}

/* ---------- closing ---------- */

- (BOOL)windowShouldClose:(NSWindow *)window {
    (void)window;
    if (self.running) {                 // stop the job first: it deletes its half-made file
        self.closeWhenDone = YES;
        [self onCancel:nil];
        return NO;
    }
    return YES;
}

- (void)windowWillClose:(NSNotification *)note {
    (void)note;
    [self clearCopied];                 // a copied seed or key doesn't outlive Yabgu
    self.seed.text = @"";
    self.key.text = @"";
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    (void)app;
    return YES;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;
    if (self.running) {
        self.quitWhenDone = YES;
        [self onCancel:nil];
        return NSTerminateLater;
    }
    return NSTerminateNow;
}

- (void)applicationWillTerminate:(NSNotification *)note {
    (void)note;
    [self clearCopied];
}

// (Yabgu's window isn't restored at all: see buildWindow. This only stops
// macOS from warning about it.)
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app {
    (void)app;
    return YES;
}

/* ---------- the menus ---------- */

- (void)onAbout:(id)sender {
    (void)sender;
    NSString *credits =
        @"File encryption with your own seed and key.\nNothing leaves your computer.\n\n"
        @"Built with:\n"
        @"Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson "
        @"and Samuel Neves (CC0 / Apache 2.0)\n"
        @"BLAKE2b by Jean-Philippe Aumasson, Samuel Neves, Zooko Wilcox-O'Hearn and "
        @"Christian Winnerlein (comes with Argon2)\n"
        @"xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna\n\n"
        @"MIT License\nhttps://github.com/kyzenia/arc-yabgu";
    NSMutableParagraphStyle *centered = [[NSMutableParagraphStyle alloc] init];
    centered.alignment = NSTextAlignmentCenter;
    NSMutableAttributedString *text = [[NSMutableAttributedString alloc] initWithString:credits attributes:@{
        NSFontAttributeName: [NSFont systemFontOfSize:11],
        NSForegroundColorAttributeName: NSColor.labelColor,
        NSParagraphStyleAttributeName: centered,
    }];
    [text addAttribute:NSLinkAttributeName value:[NSURL URLWithString:@"https://github.com/kyzenia/arc-yabgu"]
                 range:[credits rangeOfString:@"https://github.com/kyzenia/arc-yabgu"]];
    [NSApp orderFrontStandardAboutPanelWithOptions:@{
        NSAboutPanelOptionApplicationName: @"Yabgu",
        NSAboutPanelOptionApplicationVersion: @YABGU_VERSION,
        NSAboutPanelOptionVersion: @"",
        NSAboutPanelOptionCredits: text,
    }];
}

static NSMenuItem *item(NSMenu *menu, NSString *title, SEL action, NSString *key, NSEventModifierFlags mods) {
    NSMenuItem *i = [menu addItemWithTitle:title action:action keyEquivalent:key];
    i.keyEquivalentModifierMask = mods;
    return i;
}

- (void)buildMenus {
    NSMenu *bar = [[NSMenu alloc] init];
    const NSEventModifierFlags cmd = NSEventModifierFlagCommand;

    NSMenu *app = [[NSMenu alloc] initWithTitle:@"Yabgu"];
    item(app, @"About Yabgu", @selector(onAbout:), @"", 0).target = self;
    [app addItem:[NSMenuItem separatorItem]];
    item(app, @"Hide Yabgu", @selector(hide:), @"h", cmd);
    item(app, @"Hide Others", @selector(hideOtherApplications:), @"h", cmd | NSEventModifierFlagOption);
    item(app, @"Show All", @selector(unhideAllApplications:), @"", 0);
    [app addItem:[NSMenuItem separatorItem]];
    item(app, @"Quit Yabgu", @selector(terminate:), @"q", cmd);
    [bar addItemWithTitle:@"Yabgu" action:nil keyEquivalent:@""].submenu = app;

    NSMenu *file = [[NSMenu alloc] initWithTitle:@"File"];
    item(file, @"Choose File…", @selector(onChoose:), @"o", cmd).target = self;
    [file addItem:[NSMenuItem separatorItem]];
    item(file, @"Encrypt", @selector(onEncrypt:), @"e", cmd).target = self;
    item(file, @"Decrypt", @selector(onDecrypt:), @"d", cmd).target = self;
    item(file, @"Cancel", @selector(onCancel:), @".", cmd).target = self;
    [file addItem:[NSMenuItem separatorItem]];
    item(file, @"Close", @selector(performClose:), @"w", cmd);
    [bar addItemWithTitle:@"File" action:nil keyEquivalent:@""].submenu = file;

    // Without an Edit menu, ⌘C, ⌘V and the like do nothing on a Mac.
    NSMenu *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
    item(edit, @"Cut", @selector(cut:), @"x", cmd);
    item(edit, @"Copy", @selector(copy:), @"c", cmd);
    item(edit, @"Paste", @selector(paste:), @"v", cmd);
    item(edit, @"Select All", @selector(selectAll:), @"a", cmd);
    [bar addItemWithTitle:@"Edit" action:nil keyEquivalent:@""].submenu = edit;

    NSMenu *window = [[NSMenu alloc] initWithTitle:@"Window"];
    item(window, @"Minimize", @selector(performMiniaturize:), @"m", cmd);
    item(window, @"Zoom", @selector(performZoom:), @"", 0);
    [bar addItemWithTitle:@"Window" action:nil keyEquivalent:@""].submenu = window;
    NSApp.windowsMenu = window;

    NSApp.mainMenu = bar;
}

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem {
    SEL a = menuItem.action;
    if (a == @selector(onCancel:)) return self.running != NULL;
    if (a == @selector(onChoose:) || a == @selector(onEncrypt:) || a == @selector(onDecrypt:))
        return self.running == NULL;
    return YES;
}

/* ---------- the window ---------- */

static NSTextField *label(NSString *text) {
    NSTextField *l = [NSTextField labelWithString:text];
    l.font = [NSFont systemFontOfSize:14];
    l.alignment = NSTextAlignmentRight;
    return l;
}

static NSTextField *wrapping(NSString *text, CGFloat size) {
    NSTextField *l = [NSTextField wrappingLabelWithString:text];
    l.font = [NSFont systemFontOfSize:size];
    l.selectable = NO;
    l.translatesAutoresizingMaskIntoConstraints = NO;
    [l setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                forOrientation:NSLayoutConstraintOrientationHorizontal];
    return l;
}

- (void)buildWindow {
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 560, 500)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered defer:NO];
    self.window.title = @"Yabgu";
    self.window.delegate = self;
    self.window.restorable = NO;
    self.window.releasedWhenClosed = NO;
    self.window.contentMinSize = NSMakeSize(420, 460);
    [self.window center];
    NSView *page = self.window.contentView;

    // The file: a drop area with the file's icon, name, size and folder.
    self.drop = [[DropArea alloc] initWithFrame:NSZeroRect];
    self.drop.dropper = self;
    self.drop.translatesAutoresizingMaskIntoConstraints = NO;
    self.icon = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"doc" accessibilityDescription:nil]];
    self.icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:34 weight:NSFontWeightLight];
    self.icon.imageScaling = NSImageScaleProportionallyUpOrDown;
    [self.icon.widthAnchor constraintEqualToConstant:48].active = YES;
    [self.icon.heightAnchor constraintEqualToConstant:48].active = YES;
    self.fileName = [NSTextField labelWithString:@""];
    self.fileName.font = [NSFont boldSystemFontOfSize:16];
    self.fileName.lineBreakMode = NSLineBreakByTruncatingMiddle;
    self.fileName.accessibilityLabel = @"File";
    self.fileInfo = [NSTextField labelWithString:@""];
    self.fileInfo.textColor = NSColor.secondaryLabelColor;
    self.fileInfo.lineBreakMode = NSLineBreakByTruncatingHead;
    for (NSTextField *f in @[self.fileName, self.fileInfo])
        [f setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                    forOrientation:NSLayoutConstraintOrientationHorizontal];
    self.choose = [NSButton buttonWithTitle:@"Choose File…" target:self action:@selector(onChoose:)];
    NSStackView *inner = [NSStackView stackViewWithViews:@[self.icon, self.fileName, self.fileInfo, self.choose]];
    inner.orientation = NSUserInterfaceLayoutOrientationVertical;
    inner.alignment = NSLayoutAttributeCenterX;
    inner.spacing = 6;
    [inner setCustomSpacing:12 afterView:self.fileInfo];
    inner.translatesAutoresizingMaskIntoConstraints = NO;
    [self.drop addSubview:inner];
    [page addSubview:self.drop];

    // Seed and key.
    self.seedLabel = label(@"Seed");
    self.keyLabel = label(@"Key");
    self.seed = [[SecretField alloc] initWithPlaceholder:@"A whole number" label:@"Seed"];
    self.key = [[SecretField alloc] initWithPlaceholder:@"Like 987.1.242" label:@"Key"];
    for (NSTextField *f in @[self.seed.secure, self.seed.plain, self.key.secure, self.key.plain]) f.delegate = self;
    NSGridView *grid = [NSGridView gridViewWithViews:@[@[self.seedLabel, self.seed], @[self.keyLabel, self.key]]];
    grid.rowSpacing = 8;
    grid.columnSpacing = 12;
    [grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    for (NSInteger r = 0; r < 2; r++) [grid rowAtIndex:r].yPlacement = NSGridCellPlacementCenter;
    grid.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:grid];

    // Encrypt and Decrypt.
    self.encrypt = [[FilledButton alloc] initWithTitle:@"Encrypt" tonal:NO target:self action:@selector(onEncrypt:)];
    self.decrypt = [[FilledButton alloc] initWithTitle:@"Decrypt" tonal:YES target:self action:@selector(onDecrypt:)];
    NSStackView *actions = [NSStackView stackViewWithViews:@[self.encrypt, self.decrypt]];
    actions.distribution = NSStackViewDistributionFillEqually;
    actions.spacing = 12;
    actions.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:actions];

    // The progress bar and Cancel, while a job runs.
    self.progress = [[NSProgressIndicator alloc] initWithFrame:NSZeroRect];
    self.progress.style = NSProgressIndicatorStyleBar;
    self.progress.minValue = 0;
    self.progress.maxValue = 100;
    self.progress.indeterminate = NO;
    self.progressText = [NSTextField labelWithString:@" "];
    self.progressText.font = [NSFont systemFontOfSize:12];
    self.progressText.textColor = NSColor.secondaryLabelColor;
    NSStackView *bar = [NSStackView stackViewWithViews:@[self.progress, self.progressText]];
    bar.orientation = NSUserInterfaceLayoutOrientationVertical;
    bar.alignment = NSLayoutAttributeLeading;
    bar.spacing = 2;
    [self.progress.widthAnchor constraintEqualToAnchor:bar.widthAnchor].active = YES;
    self.cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(onCancel:)];
    self.progressRow = [NSStackView stackViewWithViews:@[bar, self.cancel]];
    self.progressRow.spacing = 12;
    self.progressRow.alignment = NSLayoutAttributeCenterY;
    self.progressRow.detachesHiddenViews = YES;
    self.progressRow.translatesAutoresizingMaskIntoConstraints = NO;
    self.progressRow.hidden = YES;
    [page addSubview:self.progressRow];

    // One line of news, and what happens to the files.
    self.status = wrapping(@" ", 13);
    self.status.accessibilityLabel = @"Status";
    [page addSubview:self.status];
    NSTextField *note = wrapping(@"The new file is saved next to the original, "
                                 @"and the original is deleted once the new file is safely saved.", 11);
    note.textColor = NSColor.secondaryLabelColor;
    [page addSubview:note];

    // Extra height goes to the drop area, not to the lines of text.
    NSLayoutConstraint *tall = [self.drop.heightAnchor constraintEqualToConstant:4000];
    tall.priority = 200;    // as tall as the window allows, but never resizes the window
    tall.active = YES;
    for (NSView *v in @[self.status, note, grid, actions, self.progressRow])
        [v setContentHuggingPriority:NSLayoutPriorityDefaultHigh forOrientation:NSLayoutConstraintOrientationVertical];

    NSLayoutConstraint *snug = [self.status.heightAnchor constraintEqualToConstant:34];
    snug.priority = NSLayoutPriorityDefaultLow + 1;    // grows only for a long message
    snug.active = YES;

    const CGFloat m = 18;
    [NSLayoutConstraint activateConstraints:@[
        [self.drop.topAnchor constraintEqualToAnchor:page.topAnchor constant:m],
        [self.drop.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [self.drop.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.drop.heightAnchor constraintGreaterThanOrEqualToConstant:170],
        [inner.centerYAnchor constraintEqualToAnchor:self.drop.centerYAnchor],
        [inner.leadingAnchor constraintEqualToAnchor:self.drop.leadingAnchor constant:12],
        [inner.trailingAnchor constraintEqualToAnchor:self.drop.trailingAnchor constant:-12],
        [self.fileName.widthAnchor constraintLessThanOrEqualToAnchor:inner.widthAnchor],
        [self.fileInfo.widthAnchor constraintLessThanOrEqualToAnchor:inner.widthAnchor],
        [grid.topAnchor constraintEqualToAnchor:self.drop.bottomAnchor constant:16],
        [grid.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [grid.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [actions.topAnchor constraintEqualToAnchor:grid.bottomAnchor constant:16],
        [actions.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [actions.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.progressRow.topAnchor constraintEqualToAnchor:actions.bottomAnchor constant:14],
        [self.progressRow.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [self.progressRow.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.status.topAnchor constraintEqualToAnchor:self.progressRow.bottomAnchor constant:10],
        [self.status.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [self.status.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.status.heightAnchor constraintGreaterThanOrEqualToConstant:34],
        [note.topAnchor constraintEqualToAnchor:self.status.bottomAnchor constant:6],
        [note.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [note.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [note.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-m],
    ]];

    [self setFile:nil];
    [self.window makeFirstResponder:self.choose];
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    self.copiedChange = -1;
    [self buildMenus];
    [self buildWindow];
    [self.window makeKeyAndOrderFront:nil];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) [NSApp activate];
    else
#endif
        [NSApp activateIgnoringOtherApps:YES];
    if (self.pendingOpen.count) {
        [self application:NSApp openURLs:self.pendingOpen];
        self.pendingOpen = nil;
    }
#ifdef YABGU_UI_TEST
    [self uiTest];
#endif
}

#ifdef YABGU_UI_TEST
// Only in test builds (build-mac.sh test): drives the window like a person
// would (choose a file, type the seed and key, press Encrypt, then Decrypt),
// prints what happened, and saves screenshots of the window. Used by the
// macOS job on GitHub to check that the Mac app writes the same files as the
// other systems.

- (void)shoot:(NSString *)name {
    NSView *v = self.window.contentView.superview;
    [v layoutSubtreeIfNeeded];
    [v displayIfNeeded];
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    NSString *dir = NSProcessInfo.processInfo.environment[@"YABGU_UI_TEST_DIR"] ?: @".";
    [png writeToFile:[dir stringByAppendingPathComponent:name] atomically:YES];
}

- (void)afterRun:(void (^)(void))next {
    if (self.running) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 20), dispatch_get_main_queue(), ^{
            [self afterRun:next];
        });
    } else {
        next();
    }
}

// What the test prints, in the composed form the workflow's script types
// (macOS hands out file names decomposed: "u" + a combining umlaut).
static void show(const char *what, NSString *text) {
    printf("%s %s\n", what, text.precomposedStringWithCanonicalMapping.UTF8String);
}

- (void)uiTest {
    NSDictionary *env = NSProcessInfo.processInfo.environment;
    if (env[@"YABGU_UI_TEST_DARK"]) NSApp.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    [self shoot:@"empty.png"];
    [self takeURL:[NSURL fileURLWithPath:env[@"YABGU_UI_TEST_FILE"]]];
    self.seed.text = env[@"YABGU_UI_TEST_SEED"];
    self.key.text = env[@"YABGU_UI_TEST_KEY"];
    [self shoot:@"chosen.png"];
    [self.encrypt performClick:nil];
    [self shoot:@"working.png"];
    [self afterRun:^{
        show("ENCRYPTED", self.path);
        show("STATUS", self.status.stringValue);
        if (env[@"YABGU_UI_TEST_ENCRYPT_ONLY"]) {
            fflush(stdout);
            [NSApp terminate:nil];
            return;
        }
        [self.key toggle:nil];
        [self shoot:@"encrypted.png"];
        [self.decrypt performClick:nil];
        [self afterRun:^{
            show("DECRYPTED", self.path);
            show("STATUS", self.status.stringValue);
            // Taken names are refused before anything starts.
            NSString *taken = [self.path stringByAppendingString:@YABGU_SUFFIX];
            [@"x" writeToFile:taken atomically:NO encoding:NSUTF8StringEncoding error:NULL];
            [self.encrypt performClick:nil];
            show("TAKEN", self.status.stringValue);
            [NSFileManager.defaultManager removeItemAtPath:taken error:NULL];
            // Cancelling leaves the original as it was.
            [self.encrypt performClick:nil];
            [self onCancel:nil];
            [self afterRun:^{
                show("CANCEL", self.status.stringValue);
                printf("LEFTOVER %d\n", [NSFileManager.defaultManager fileExistsAtPath:taken]);
                // A copied seed gets the marks.
                [self putOnClipboard:@"123"];
                NSArray *types = NSPasteboard.generalPasteboard.types;
                printf("MARKS %d %d\n", [types containsObject:CONCEALED], [types containsObject:TRANSIENT]);
                [self clearCopied];
                printf("CLEARED %d\n", [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] == nil);
                fflush(stdout);
                [NSApp terminate:nil];
            }];
        }];
    }];
}
#endif

@end

int main(int argc, const char **argv) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        static Yabgu *yabgu;
        yabgu = [[Yabgu alloc] init];
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        app.delegate = yabgu;
        [app run];
    }
    return 0;
}
