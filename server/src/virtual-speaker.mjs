// virtual-speaker-v1 (Host apps/windows_host/src/virtual_speaker.hpp): a
// desktop without a sound output device gets a virtual USB speaker from its
// Host while it is streamed, so its sound comes without a device in Proxmox.
// The Host says so in its report while it can (its USB driver is there). The
// broker takes no part in it: it only stops telling the list that such a
// desktop has no sound (vm-audio-v1 `audio`, read by every released client).
// Never a reason to refuse or end a connection.
export const virtualSpeakerProtocol = 'virtual-speaker-v1';

// Host capability: exactly the marker; anything else is omitted.
export const virtualSpeakerCapability = value => value?.virtualSpeakerProtocol === virtualSpeakerProtocol;
