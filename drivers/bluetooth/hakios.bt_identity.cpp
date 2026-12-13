#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>

extern "C" bool HakiosBluetoothIdentity(const uint8_t *address, bool ready);

class HakiosBluetooth : public IOService {
	OSDeclareDefaultStructors(HakiosBluetooth);
};

OSDefineMetaClassAndStructors(HakiosBluetooth, IOService);
static HakiosBluetooth *identity;

bool
HakiosBluetoothIdentity(const uint8_t *address, bool ready)
{
	if (address == NULL) {
		if (identity != NULL) {
			identity->setProperty("HakiosTransportReady", false);
		}
		return false;
	}
	uint8_t public_order[6];
	unsigned nonzero = 0;

	for (unsigned i = 0; i < 6; i++) {
		public_order[i] = address[5 - i];
		nonzero |= address[i];
	}
	if (nonzero == 0 || (public_order[0] & 1) != 0) {
		return false;
	}
	if (identity == NULL) {
		IOService *platform = IOService::getPlatform();
		IORegistryEntry *armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
		HakiosBluetooth *made = OSTypeAlloc(HakiosBluetooth);

		if (platform == NULL || armio == NULL || made == NULL || !made->init()) {
			OSSafeReleaseNULL(armio);
			OSSafeReleaseNULL(made);
			return false;
		}
		made->setName("bluetooth");
		OSData *name = OSData::withBytes("bluetooth", sizeof("bluetooth"));
		OSData *compatible = OSData::withBytes("qcom,wcn6855-bt", sizeof("qcom,wcn6855-bt"));

		if (name == NULL || compatible == NULL) {
			OSSafeReleaseNULL(name);
			OSSafeReleaseNULL(compatible);
			armio->release();
			made->release();
			return false;
		}
		made->setProperty("name", name);
		made->setProperty("compatible", compatible);
		name->release();
		compatible->release();
		made->setProperty("local-mac-address", public_order, sizeof(public_order));
		uint32_t h4_encoding = 1;
		made->setProperty("transport-encoding", &h4_encoding, sizeof(h4_encoding));
		made->setProperty("HakiosTransportReady", ready);
		if (!made->attach(platform)) {
			armio->release();
			made->release();
			return false;
		}
		if (!made->attachToParent(armio, gIODTPlane) || !made->start(platform)) {
			made->detachFromParent(armio, gIODTPlane);
			made->detach(platform);
			armio->release();
			made->release();
			return false;
		}
		armio->release();
		made->registerService();
		identity = made;
		IOLog("HakiosBluetooth: real controller identity published; address omitted; transport ready=%u\n", ready);
	} else {
		identity->setProperty("local-mac-address", public_order, sizeof(public_order));
		identity->setProperty("HakiosTransportReady", ready);
	}
	return true;
}
