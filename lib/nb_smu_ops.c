// SPDX-License-Identifier: LGPL
/* Copyright (C) 2018-2019 Jiaxun Yang <jiaxun.yang@flygoat.com> */
/* Ryzen NB SMU Service Request Operations */
#ifdef _WIN32
#define SLEEP_MS(ms) Sleep(ms)
#endif
#include <stdlib.h>

#include "ryzenadj.h"

#define MP1_C2PMSG_MESSAGE_ADDR_1        0x3B10528
#define MP1_C2PMSG_RESPONSE_ADDR_1       0x3B10564
#define MP1_C2PMSG_ARG_BASE_1            0x3B10998

/* For Vangogh and Rembrandt */
#define MP1_C2PMSG_MESSAGE_ADDR_2        0x3B10528
#define MP1_C2PMSG_RESPONSE_ADDR_2       0x3B10578
#define MP1_C2PMSG_ARG_BASE_2            0x3B10998

/* For Strix Point */
#define MP1_C2PMSG_MESSAGE_ADDR_3	0x3b10928
#define MP1_C2PMSG_RESPONSE_ADDR_3	0x3b10978
#define MP1_C2PMSG_ARG_BASE_3		0x3b10998

#define PSMU_C2PMSG_MESSAGE_ADDR_1          0x3B10a20
#define PSMU_C2PMSG_RESPONSE_ADDR_1         0x3B10a80
#define PSMU_C2PMSG_ARG_BASE_1              0x3B10a88

/* For Dragon and Fire Range */
#define MP1_C2PMSG_MESSAGE_ADDR_4	0x3B10530
#define MP1_C2PMSG_RESPONSE_ADDR_4	0x3B1057C
#define MP1_C2PMSG_ARG_BASE_4		0x3B109C4

#define PSMU_C2PMSG_MESSAGE_ADDR_2          0x03B10524
#define PSMU_C2PMSG_RESPONSE_ADDR_2         0x03B10570
#define PSMU_C2PMSG_ARG_BASE_2              0x03B10A40

/*
* All the SMU have the same TestMessage as for now
* Correct me if they don't
*/
#define SMU_TEST_MSG 0x1

static uint32_t c2pmsg_argX_addr(const uint32_t base, const uint32_t offt) {
	return base + 4 * offt;
}

uint32_t smu_service_req(smu_t smu, const uint32_t id, smu_service_args_t *args) {
	uint32_t response = 0;
	if (smu_transaction_begin(smu->os_access) != 0)
		return REP_MSG_IO_ERROR;
#ifdef _WIN32
	smu->os_access->last_error = 0;
	if (smu->request_pending) {
		for (unsigned int poll_count = 0; poll_count < 10000; ++poll_count) {
			response = smn_reg_read(smu->os_access, smu->rep);
			if (smu->os_access->last_error)
				goto io_error;
			if (response != 0)
				break;
			SLEEP_MS(1);
		}
		if (response == 0) {
			smu_transaction_end(smu->os_access);
			return REP_MSG_TIMEOUT;
		}
		smu->request_pending = false;
		if (response == REP_MSG_CmdRejectedBusy) {
			smu_transaction_end(smu->os_access);
			return response;
		}
	}
	response = smn_reg_read(smu->os_access, smu->rep);
	if (smu->os_access->last_error)
		goto io_error;
	if (response == REP_MSG_CmdRejectedBusy) {
		smu_transaction_end(smu->os_access);
		return response;
	}
#endif
	smn_reg_write(smu->os_access, smu->rep, 0);
#ifdef _WIN32
	if (smu->os_access->last_error)
		goto io_error;
#endif
	for (unsigned int i = 0; i < 6; ++i) {
		smn_reg_write(smu->os_access, c2pmsg_argX_addr(smu->arg_base, i),
			((uint32_t *)args)[i]);
#ifdef _WIN32
		if (smu->os_access->last_error)
			goto io_error;
#endif
	}
	smn_reg_write(smu->os_access, smu->msg, id);
#ifdef _WIN32
	if (smu->os_access->last_error)
		goto io_error;
#endif
#ifdef _WIN32
	smu->request_pending = true;
	for (unsigned int poll_count = 0; poll_count < 10000; ++poll_count) {
		response = smn_reg_read(smu->os_access, smu->rep);
		if (smu->os_access->last_error)
			goto io_error;
		if (response != 0)
			break;
		SLEEP_MS(1);
	}
	if (response == 0) {
		smu_transaction_end(smu->os_access);
		return REP_MSG_TIMEOUT;
	}
	smu->request_pending = false;
#else
	while (response == 0)
		response = smn_reg_read(smu->os_access, smu->rep);
#endif
	for (unsigned int i = 0; i < 6; ++i) {
		((uint32_t *)args)[i] = smn_reg_read(smu->os_access,
			c2pmsg_argX_addr(smu->arg_base, i));
#ifdef _WIN32
		if (smu->os_access->last_error)
			goto io_error;
#endif
	}
	smu_transaction_end(smu->os_access);
	return response;
#ifdef _WIN32
io_error:
	smu_transaction_end(smu->os_access);
	return REP_MSG_IO_ERROR;
#endif
}

static int smu_service_test(smu_t smu) {
	uint32_t response = 0;
	if (smu_transaction_begin(smu->os_access) != 0)
		return 0;
#ifdef _WIN32
	smu->os_access->last_error = 0;
#endif
	smn_reg_write(smu->os_access, smu->rep, 0);
	smn_reg_write(smu->os_access, smu->arg_base, 0x47);
#ifdef _WIN32
	if (smu->os_access->last_error)
		goto test_error;
#endif
#ifdef _WIN32
	if (smn_reg_read(smu->os_access, smu->arg_base) != 0x47)
		goto test_error;
#else
	if (smn_reg_read(smu->os_access, smu->arg_base) != 0x47) {
		smu_transaction_end(smu->os_access);
		return 0;
	}
#endif
	smn_reg_write(smu->os_access, smu->msg, SMU_TEST_MSG);
#ifdef _WIN32
	if (smu->os_access->last_error)
		goto test_error;
#endif
#ifdef _WIN32
	for (unsigned int i = 0; i < 10000 && response == 0; ++i) {
		response = smn_reg_read(smu->os_access, smu->rep);
		if (smu->os_access->last_error)
			goto test_error;
		if (response == 0)
			SLEEP_MS(1);
	}
#else
	while (response == 0)
		response = smn_reg_read(smu->os_access, smu->rep);
#endif
	smu_transaction_end(smu->os_access);
	return response == REP_MSG_OK;
#ifdef _WIN32
test_error:
	smu_transaction_end(smu->os_access);
	return 0;
#endif
}

smu_t get_smu(os_access_obj_t *obj, const int smu_type) {
	smu_t smu = malloc(sizeof(*smu));

	if (smu == NULL)
		return NULL;

	smu->os_access = obj;

	/* Fill SMU information */
	switch(smu_type){
		case TYPE_MP1:
			switch (cpuid_get_family()) {
			case FAM_REMBRANDT:
			case FAM_VANGOGH:
			case FAM_MENDOCINO:
			case FAM_PHOENIX:
			case FAM_HAWKPOINT:
				smu->msg = MP1_C2PMSG_MESSAGE_ADDR_2;
				smu->rep = MP1_C2PMSG_RESPONSE_ADDR_2;
				smu->arg_base = MP1_C2PMSG_ARG_BASE_2;
				break;
			case FAM_KRACKANPOINT:
			case FAM_STRIXPOINT:
			case FAM_STRIXHALO:
				smu->msg = MP1_C2PMSG_MESSAGE_ADDR_3;
				smu->rep = MP1_C2PMSG_RESPONSE_ADDR_3;
				smu->arg_base = MP1_C2PMSG_ARG_BASE_3;
				break;
			case FAM_DRAGONRANGE:
			case FAM_FIRERANGE:
				smu->msg = MP1_C2PMSG_MESSAGE_ADDR_4;
				smu->rep = MP1_C2PMSG_RESPONSE_ADDR_4;
				smu->arg_base = MP1_C2PMSG_ARG_BASE_4;
				break;
			default:
				smu->msg = MP1_C2PMSG_MESSAGE_ADDR_1;
				smu->rep = MP1_C2PMSG_RESPONSE_ADDR_1;
				smu->arg_base = MP1_C2PMSG_ARG_BASE_1;
				break;
			}
			break;
		case TYPE_PSMU:
			switch (cpuid_get_family()) {
			case FAM_DRAGONRANGE:
			case FAM_FIRERANGE:
				smu->msg = PSMU_C2PMSG_MESSAGE_ADDR_2;
				smu->rep = PSMU_C2PMSG_RESPONSE_ADDR_2;
				smu->arg_base = PSMU_C2PMSG_ARG_BASE_2;
				break;
			default:
				smu->msg = PSMU_C2PMSG_MESSAGE_ADDR_1;
				smu->rep = PSMU_C2PMSG_RESPONSE_ADDR_1;
				smu->arg_base = PSMU_C2PMSG_ARG_BASE_1;
				break;
			}
			break;
		default:
			DBG("Failed to get SMU, unknown SMU_TYPE: %i\n", smu_type);
			goto err;
			break;
	}

	if(smu_service_test(smu)){
		return smu;
	} else {
		DBG("Failed to get SMU, SMU_TYPE: %i\n", smu_type);
		goto err;
	}
err:
	free(smu);
	return NULL;
}
