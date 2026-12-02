// UnSpike and spike2-vpx side by side, from each project's documentation.
// Facts only: one row per topic, '' where a project has no such feature.
// Cells are HTML.

export const SPIKE2VPX_VERSION = '0.5.1';

export const rows = [
  {
    topic: 'How the game runs',
    unspike: "The card's ARM programs are recompiled to x64 (dynarmic) inside one Windows process; Linux system calls are translated to Win32",
    spike2vpx: "A Linux runtime in WSL&nbsp;2; the card's ARM programs run inside a chroot",
  },
  {
    topic: 'Windows requirements',
    unspike: 'Windows 10/11 64-bit',
    spike2vpx: 'Windows 10 build 19044+ x64, WSL&nbsp;2, hardware virtualization',
  },
  {
    topic: 'Administrator rights',
    unspike: 'Not used; the VPX connector is registered for the current user',
    spike2vpx: 'Requested at setup (Virtual Machine Platform, WSL, controller registration)',
  },
  {
    topic: 'Installation',
    unspike: 'A folder to unzip; it can be moved or copied',
    spike2vpx: 'A Windows installer; separate folders for the WSL runtime and the card cache',
  },
  {
    topic: 'Card image',
    unspike: 'Read in place from <code>roms\\</code>; recognised by size and MD5',
    spike2vpx: 'Imported into a card cache (raw images or ZIP); option to get the image from Stern',
  },
  {
    topic: 'Visual Pinball X connector',
    unspike: '<code>UnSpike.Controller</code>',
    spike2vpx: '<code>Spike2Vpx.Controller</code>',
  },
  {
    topic: 'Tables mapped',
    unspike: '19 titles (30 maps), the same as spike2-vpx 0.5.1; a title plays once its card is known (16 cards today)',
    spike2vpx: '19 titles (30 maps)',
  },
  {
    topic: 'Without Visual Pinball',
    unspike: 'The game can run alone in a window, cabinet on the keyboard',
    spike2vpx: '',
  },
  {
    topic: 'VR',
    unspike: '',
    spike2vpx: 'VPX OpenGL build, Stern LCD in the VR backbox',
  },
  {
    topic: 'Cabinet lighting',
    unspike: '',
    spike2vpx: 'Expression lighting (blades, speakers, topper)',
  },
  {
    topic: 'Front ends',
    unspike: '',
    spike2vpx: 'Launch script export (LaunchBox and others)',
  },
  {
    topic: 'Written in',
    unspike: 'C++',
    spike2vpx: 'Python (Tk app) with C guest libraries',
  },
  {
    topic: 'Version',
    unspike: '0.1.0',
    spike2vpx: SPIKE2VPX_VERSION,
  },
  {
    topic: 'Licence',
    unspike: 'MIT',
    spike2vpx: 'MIT',
  },
];

// What both projects have in common.
export const shared = [
  "Both run the game from the user's own SD card image; neither ships Stern code or data.",
  "Both use spike2-vpx's hardware shim, which stands in for the display processor, NVRAM and node-board bus.",
  "Both rewire community Visual Pinball X tables with the same table maps; UnSpike's patchers are C++ ports of spike2-vpx's and are checked against them.",
  'Both are released under the MIT licence.',
];
