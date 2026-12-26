#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>

extern "C" bool HakiosBluetoothIdentity(const uint8_t *address, bool ready);
extern "C" bool HakiosBluetoothIdentityH4BC(const uint8_t *address, bool ready);

class HakiosBluetooth : public IOService {
	OSDeclareDefaultStructors(HakiosBluetooth);
};

OSDefineMetaClassAndStructors(HakiosBluetooth, IOService);
static HakiosBluetooth *identity;

static bool
hakios_bt_publish_identity(const uint8_t *address, bool ready, bool h4bc)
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
		uint32_t encoding = h4bc ? 3u : 1u;
		made->setProperty("transport-encoding", &encoding, sizeof(encoding));
		if (h4bc) {
			uint32_t speed = 3000000u;
			made->setProperty("transport-speed", &speed, sizeof(speed));
		}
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
		IOLog("HakiosBluetooth: real controller identity published (transport=%s); address omitted; ready=%u\n", h4bc ? "H4BC" : "H4", ready);
	} else {
		identity->setProperty("local-mac-address", public_order, sizeof(public_order));
		identity->setProperty("HakiosTransportReady", ready);
	}
	return true;
}

bool
HakiosBluetoothIdentity(const uint8_t *address, bool ready)
{
	return hakios_bt_publish_identity(address, ready, false);
}

bool
HakiosBluetoothIdentityH4BC(const uint8_t *address, bool ready)
{
	return hakios_bt_publish_identity(address, ready, true);
}
